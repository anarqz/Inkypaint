#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Runs a command in a memory-limited, low-priority cgroup with a hard timeout and
# a once-a-second log of memory and IO pressure, so a test launch cannot freeze the
# desktop and shows what it cost.
#
#   tools/safe_run.sh [-t SECONDS] [-m GIB] [-o CSV] -- command args...
#
# MemoryHigh (80% of the ceiling) makes the kernel reclaim from the run before the
# whole machine stalls. MemoryMax kills the run instead of the desktop.
set -euo pipefail

timeout_s=120
max_gib=10
csv=""
while getopts "t:m:o:" opt; do
    case $opt in
        t) timeout_s=$OPTARG ;;
        m) max_gib=$OPTARG ;;
        o) csv=$OPTARG ;;
        *) exit 2 ;;
    esac
done
shift $((OPTIND - 1))
[ "${1:-}" = "--" ] && shift
[ $# -gt 0 ] || { echo "usage: $0 [-t sec] [-m GiB] [-o csv] -- cmd..." >&2; exit 2; }

[ -n "$csv" ] || csv="${TMPDIR:-/tmp}/safe_run.$(date +%s).csv"
high_mib=$((max_gib * 1024 * 8 / 10))
unit="safe-run-$$"

systemd-run --user --scope -q --unit="$unit" \
    -p MemoryHigh="${high_mib}M" -p MemoryMax="${max_gib}G" -p MemorySwapMax=2G \
    -p CPUWeight=20 -p IOWeight=20 \
    nice -n 19 ionice -c3 timeout -k 10 "$timeout_s" "$@" &
runner=$!

cg=""
for _ in $(seq 1 50); do
    cg=$(systemctl --user show "$unit.scope" -p ControlGroup --value 2>/dev/null || true)
    [ -n "$cg" ] && break
    sleep 0.1
done

echo "t,cg_mem_mib,cg_swap_mib,mem_some10,mem_full10,io_some10,io_full10,avail_mib" > "$csv"
t0=$(date +%s)
while kill -0 "$runner" 2>/dev/null; do
    d="/sys/fs/cgroup$cg"
    cm=$(( $(cat "$d/memory.current" 2>/dev/null || echo 0) / 1048576 ))
    cs=$(( $(cat "$d/memory.swap.current" 2>/dev/null || echo 0) / 1048576 ))
    mp=$(awk '/^some/{split($2,a,"=");s=a[2]} /^full/{split($2,a,"=");f=a[2]} END{print s","f}' /proc/pressure/memory)
    ip=$(awk '/^some/{split($2,a,"=");s=a[2]} /^full/{split($2,a,"=");f=a[2]} END{print s","f}' /proc/pressure/io)
    av=$(( $(awk '/MemAvailable/{print $2}' /proc/meminfo) / 1024 ))
    echo "$(( $(date +%s) - t0 )),$cm,$cs,$mp,$ip,$av" >> "$csv"
    sleep 1
done

rc=0
wait "$runner" || rc=$?
echo "safe_run: exit $rc, pressure log $csv" >&2
awk -F, 'NR>1{ if($2>m)m=$2; if($5>f)f=$5; if($7>g)g=$7 }
    END{printf "safe_run: peak cgroup %d MiB, peak memory full10 %.1f, peak io full10 %.1f\n", m, f, g}' "$csv" >&2
exit "$rc"
