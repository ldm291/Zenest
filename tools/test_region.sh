#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Inputs are read-only. Only generated test state is written to the temp directory.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${ROM_DIR:?H717ROM1 folder}" "${FIXTURES:?parent of the Glacier fixtures}"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/zenest-region.XXXXXXXX")
printf 'Local traces and checkpoints in %s\n' "$tmp"
s=components/h717_cpu_c
rom=$ROM_DIR/Para_Glacier.h717rom1.bin
flags=(-std=gnu11 -O2 -g -I"$s" -Icomponents/paradise_headers -Imain
       -DH717_CONTROL_CHAIN=1 -DH717_FAST_CMP=1)
if [[ ${SANITIZE:-1} == 1 ]]; then
    flags+=(-fsanitize=address,undefined -fno-sanitize-recover=all)
fi
if [[ -n ${GLACIER_PRAM:-} ]]; then
    python3 tools/translate_glacier.py "$GLACIER_PRAM" >"$tmp/generated"
    cmp "$tmp/generated" "$s/glacier_cfg.inc"
fi
"${CC:-clang}" "${flags[@]}" -c "$s/h717_cpu.c" -o "$tmp/cpu.o"
for mode in D E F; do
    cfg=1
    palette=0
    if [[ $mode == D ]]; then cfg=0; fi
    if [[ $mode == F ]]; then palette=1; fi
    cc=("${CC:-clang}" "${flags[@]}" -DH717_GLACIER_CFG=$cfg -DH717_CFG_PALETTE=$palette)
    for test in test_thumb_edges test_thumb_window test_glacier_blocks test_glacier_cfg; do
        if [[ $mode == D && $test == test_glacier_cfg ]]; then continue; fi
        "${cc[@]}" "tools/$test.c" "$tmp/cpu.o" -o "$tmp/$test"
        "$tmp/$test" "$rom" >"$tmp/$test.$mode"
        if [[ $test == test_thumb_window ]]; then cmp "$tmp/$test.D" "$tmp/$test.$mode"; fi
    done
    "${cc[@]}" -c "$s/h717_machine.c" -o "$tmp/m.o"
    for test in thumb_replay test_paradise; do
        "${cc[@]}" "tools/$test.c" "$tmp/cpu.o" "$tmp/m.o" -o "$tmp/$test"
    done
    for n in countdown-replay h717-scene-long h717-readonly-fixture; do
        "$tmp/thumb_replay" "$rom" "$FIXTURES/$n/GLACIER.CHK" "$FIXTURES/$n/GLACIER.CSV" "$tmp/$n.$mode.chk" >"$tmp/$n.$mode.csv"
        for ext in csv chk; do cmp "$tmp/$n.D.$ext" "$tmp/$n.$mode.$ext"; done
        if [[ -n ${RUST_CHECKPOINTS:-} ]]; then
            oracle=$n
            if [[ $n == h717-readonly-fixture ]]; then oracle=countdown-replay; fi
            cmp "$tmp/$n.$mode.chk" "$RUST_CHECKPOINTS/$oracle.play.chk"
        fi
    done
    "$tmp/test_paradise" "$ROM_DIR"/Para_*.h717rom1.bin
    echo "$mode passed"
done
