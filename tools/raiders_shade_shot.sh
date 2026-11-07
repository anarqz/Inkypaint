#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Runs Raiders headless from local/upstream-validation/recompiled-shade (a reflink copy of the test build, with the
# user's Eglantine save in it, so the hub matches local/references/eglantine_hub.png) and takes one 4K screenshot.
#   tools/raiders_shade_shot.sh OUT_PREFIX [EXTRA_ARGS...]    writes OUT_PREFIX.ppm
# The runtime in that folder is copied from build-pauth first.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
v=$root/local/upstream-validation
d=$v/recompiled-shade
out=${1:?output prefix}; shift
avail=$(( $(awk '/MemAvailable/{print $2}' /proc/meminfo) / 1024 ))
[ "$avail" -ge 9000 ] || { echo "only $avail MiB available, need 9000" >&2; exit 3; }
cp "$root/build-pauth/scarletnx" "$d/0400380020056000.new" && mv "$d/0400380020056000.new" "$d/0400380020056000"
export XDG_CACHE_HOME=$v/cache XDG_DATA_HOME=$v/data
cd "$d"
"$root/tools/safe_run.sh" -t 150 -m 11 -o "${PRESSURE_CSV:-/tmp/raiders_shade_pressure.csv}" -- \
    ./0400380020056000 --headless --memory_fit_mode=1 --seconds=64 --script=30000:300 --shot="$out" "$@" > run.shade.out 2>&1 || true
tail -n 2 run.shade.out | cut -c1-160
