#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
cd "$(dirname "$0")/.."
: "${PIX_DIR:?folder with Pix ROMs}"
d=components/pix_core
t=$(mktemp -d "${TMPDIR:-/tmp}/zenest-regions.XXXXXXXX")
cc="clang -O2 -DPIX_FAST_SYS=1 -DPIX_STREAM=0 -DPIX_FAST_UMULL=1 -DPIX_FAST_BRANCH=0 -DPIX_FAST_CC=1 -DPIX_FETCH_INLINE=1 -DPIX_V2_SHIFT=1 -DTAMANEST_CORE_TIMING -Itools/pix_host -I$d -I$d/port -fsanitize=address,undefined -fno-sanitize-recover=all"
for v in 0 1; do
 $cc -DPIX_REGIONS=$v tools/pix_host/compare.c $d/pix_session.c $d/port/pix_*.c -o "$t/pix$v"
 for game in party wave2_v3;do
   for mode in skip full; do
     extra=()
     if [ "$mode" = full ]; then extra=(force); fi
     file="$t/$game.$v.$mode"
     "$t/pix$v" "$PIX_DIR/fw_pix_$game.BIN" ${extra[@]+"${extra[@]}"} >"$file"
     cmp <(head -601 "$t/$game.0.skip") <(head -601 "$file")
     echo "$game $v $mode $(tail -2 "$file" | head -1)"
   done
 done
done
rest=()
for f in "$d"/port/pix_*.c; do
 if [[ ${f##*/} != pix_cpu.c ]]; then rest+=("$f"); fi
done
$cc -DPIX_REGIONS=1 -DPIX_SYS_AB=1 tools/pix_host/test_regions.c "$d/pix_session.c" "${rest[@]}" -o "$t/unit"
"$t/unit"
