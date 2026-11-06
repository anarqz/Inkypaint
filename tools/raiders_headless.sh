#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Runs the Raiders test build headless for N seconds (default 60) inside tools/safe_run.sh.
# Needs 9 GB of available memory. Prints the tail of the log and the pressure summary.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
v=$root/local/upstream-validation
d=$v/recompiled-debug/0400380020056000
secs=${1:-60}
avail=$(( $(awk '/MemAvailable/{print $2}' /proc/meminfo) / 1024 ))
[ "$avail" -ge 9000 ] || { echo "only $avail MiB available, need 9000" >&2; exit 3; }
export XDG_CACHE_HOME=$v/cache XDG_DATA_HOME=$v/data
cd "$d"
"$root/tools/safe_run.sh" -t $((secs + 70)) -m 11 -o "${PRESSURE_CSV:-/tmp/raiders_pressure.csv}" -- \
    ./0400380020056000 --headless --memory_fit_mode=1 --seconds="$secs" > run.out 2>&1 || true
tail -n 4 run.out | cut -c1-200
