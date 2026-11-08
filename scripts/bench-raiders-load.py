#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
"""Time a Splatoon Raiders map load, N runs, and print one number for each run.

It starts the game with the scripted input that opens the first level (ZR+ZL, the X menu, three A presses), then reads
the game's own log. A run that did not start the level is named and left out. The load time is the seconds from the last A press to the first two frame rate lines in a row at
the target rate or above. The run also prints the readback totals. One number is easy to compare across builds, and
the spread between runs is large, so use five runs or more.

    scripts/bench-raiders-load.py GAME_DIR [--runs 5] [--seconds 130] [--exe NAME] [--fps 55]

GAME_DIR is the recompiled folder of the game (it holds the executable, the .ini and the .log). The script changes
nothing in it. Linux only, as it starts the executable directly.
"""
import argparse
import os
import re
import statistics
import subprocess
import sys

# the script's presses, in milliseconds after the start (docs: --script=ms:hexbuttons)
SCRIPT = "30000:300,38000:4,41000:1,44000:1,47000:1"
LAST_PRESS_S = 47.0
# A level load makes about 68000 texel readbacks, and the hub alone about 47000. A run with fewer did not start the
# level (the presses missed the menu, which the timing of the scripted input allows), so its number is not a load time
MIN_READBACKS = 60000

FPS_LINE = re.compile(r"^\[\s*([0-9.]+)\] perf: ([0-9.]+) frames a second")
READBACKS = re.compile(r"nvn: texel readbacks (\d+) calls, \d+ bytes, ([0-9.]+) s in calls")


def one_run(game_dir, exe, seconds, fps):
    log = os.path.join(game_dir, exe + ".log")
    if os.path.exists(log):
        os.remove(log)
    subprocess.run(
        [os.path.join(game_dir, exe), "--seconds=%d" % seconds, "--script=" + SCRIPT],
        cwd=game_dir, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=seconds + 120, check=False)
    rates, calls, call_s = [], 0, 0.0
    with open(log, errors="replace") as f:
        for line in f:
            m = FPS_LINE.match(line)
            if m:
                rates.append((float(m.group(1)), float(m.group(2))))
                continue
            m = READBACKS.search(line)
            if m:
                calls, call_s = int(m.group(1)), float(m.group(2))
    # the load ends at the first of two lines in a row at the target rate, after the last press
    for (t1, r1), (_, r2) in zip(rates, rates[1:]):
        if t1 > LAST_PRESS_S + 5 and r1 >= fps and r2 >= fps:
            return t1 - LAST_PRESS_S, calls, call_s
    return None, calls, call_s


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("game_dir")
    p.add_argument("--runs", type=int, default=5)
    p.add_argument("--seconds", type=int, default=130)
    p.add_argument("--exe", default="0400380020056000")
    p.add_argument("--fps", type=float, default=55.0)
    a = p.parse_args()
    times = []
    for i in range(a.runs):
        t, calls, call_s = one_run(a.game_dir, a.exe, a.seconds, a.fps)
        started = calls >= MIN_READBACKS
        shown = ("no steady frame rate in %d s" % a.seconds if t is None
                 else "%.1f s" % t if started else "not a level load, the level did not start")
        print("run %d: load %s, %d texel readbacks, %.1f s in them" % (i + 1, shown, calls, call_s), flush=True)
        if t is not None and started:
            times.append(t)
    if times:
        print("median %.1f s, min %.1f s, max %.1f s over %d of %d runs"
              % (statistics.median(times), min(times), max(times), len(times), a.runs))
    else:
        print("no run finished the load: raise --seconds, or check that the game reaches the level")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
