#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
cd "$(dirname "$0")/.."
: "${PIX_DIR:?folder with fw_pix_party.BIN}"
d=components/pix_core
t=$(mktemp -d "${TMPDIR:-/tmp}/zenest-pix.XXXXXXXX")
for v in 0 1 2 3; do
 ram=$((v%2))
 shift_on=$((v/2))
 cc="clang -O2 -DPIX_FAST_SYS=1 -DPIX_STREAM=0 -DPIX_FAST_UMULL=1 -DPIX_FAST_BRANCH=0 -DPIX_FAST_CC=1 -DPIX_FETCH_INLINE=1 -DPIX_V2_RAM=$ram -DPIX_V2_SHIFT=$shift_on -DTAMANEST_CORE_TIMING -Itools/pix_host -I$d -I$d/port"
 $cc -fsanitize=address,undefined -fno-sanitize-recover=all tools/pix_host/compare.c $d/pix_session.c $d/port/pix_*.c -o $t/pix$v
 for game in party wave2_v3;do
 rom="$PIX_DIR"/fw_pix_$game.BIN
 echo "game=$game variant=$v"
 $t/pix$v "$rom" >$t/$game.$v.skip
 $t/pix$v "$rom" force >$t/$game.$v.full
 for other in $t/$game.0.skip $t/$game.$v.full;do
 cmp <(head -600 "$other") <(head -600 "$t/$game.$v.skip")
 done
 test "$(tail -2 "$t/$game.0.skip" | head -1 | cut -d= -f5)" = "$(tail -2 "$t/$game.$v.skip" | head -1 | cut -d= -f5)"
 cmp <(tail -2 "$t/$game.$v.full" | head -1) <(tail -2 "$t/$game.$v.skip" | head -1)
 tail -2 $t/$game.$v.skip
 done
done
# White-box test replaces the pix_cpu.c translation unit and uses the
# remaining port sources exactly once.
rest=()
for f in "$d"/port/pix_*.c; do
    if [[ ${f##*/} != pix_cpu.c ]]; then rest+=("$f"); fi
done
$cc -fsanitize=address,undefined -fno-sanitize-recover=all tools/pix_host/test_block_transfer.c "$d/pix_session.c" "${rest[@]}" -o "$t/masks"
"$t/masks"
