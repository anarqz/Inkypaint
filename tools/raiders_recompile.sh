#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Recompiles Raiders into the test build's folder in the cheapest way that still gives the code you ask for.
#
#   tools/raiders_recompile.sh [dev|fast|full] [JOBS]
#
# What makes it quick is the unit cache, which keys each compiled code unit on its IR (src/nx/loader/unit_cache.c). A
# recompile after a change that leaves a unit's IR alone takes the unit's object from the cache: 24 to 28 s against
# 740 s for a game of 255 units. So the cache folder must be the same one every time, and must not be cleaned. This
# script always uses local/upstream-validation/cache, which is also where raiders_headless.sh runs from.
#
#   dev   -O0. The fastest compile and the slowest code (about 44 fps in the title scene). Use it to test a runtime or
#         a decoder change.
#   fast  -O2 with llvm_batch=ipo: about two thirds of full's compile time, for slightly bigger code. The default.
#   full  -O2 as the release build is made.
#
# The old module is kept as <id>_code.so.prev until the new one is complete, so a failed recompile leaves a game that
# still runs. Run it through the memory cap: a unit compiles in 1 GB or more per job, so JOBS defaults to 3.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
v=$root/local/upstream-validation
mode=${1:-fast}
jobs=${2:-3}
src=${RAIDERS_DUMP:-/run/media/Windows/nsp/raiders-dump/raiders-dump}
out=$v/recompiled-debug
runtime=${RAIDERS_RUNTIME:-$root/build-pauth/scarletnx}
id=0400380020056000

case $mode in
    dev)  opts=(-O 0) ;;
    fast) opts=(-O 2 --llvm_batch=ipo) ;;
    full) opts=(-O 2) ;;
    *) echo "usage: $0 [dev|fast|full] [JOBS]" >&2; exit 2 ;;
esac
[ -d "$src/exefs" ] || { echo "no dump at $src (RAIDERS_DUMP)" >&2; exit 2; }
[ -x "$runtime" ] || { echo "no runtime at $runtime (RAIDERS_RUNTIME)" >&2; exit 2; }
avail=$(( $(awk '/MemAvailable/{print $2}' /proc/meminfo) / 1024 ))
need=$(( jobs * 1500 + 1500 ))
[ "$avail" -ge "$need" ] || { echo "only $avail MiB available, $jobs jobs need about $need" >&2; exit 3; }

export XDG_CACHE_HOME=$v/cache XDG_DATA_HOME=$v/data
mkdir -p "$out" "$root/logs"
log=$root/logs/raiders_recompile_$mode.log
[ -f "$out/$id/${id}_code.so" ] && cp -f "$out/$id/${id}_code.so" "$out/$id/${id}_code.so.prev"
start=$(date +%s)
"$root/tools/safe_run.sh" -t 14400 -m 11 -o "${PRESSURE_CSV:-/tmp/raiders_recompile_pressure.csv}" -- \
    "$runtime" -r "$src" --outdir "$out" --runtime "$runtime" --jobs "$jobs" "${opts[@]}" > "$log" 2>&1 || {
        echo "recompile failed, see $log" >&2
        [ -f "$out/$id/${id}_code.so.prev" ] && mv -f "$out/$id/${id}_code.so.prev" "$out/$id/${id}_code.so"
        exit 1
    }
echo "recompiled in $(( $(date +%s) - start )) s ($mode, $jobs jobs)"
grep -E 'unit cache:|LLVM module:' "$log" | tail -n 2 | cut -c1-160
