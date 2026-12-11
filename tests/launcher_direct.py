#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the real windowless entry point with a synthetic runtime on macOS/Linux.

Usage: python3 tests/launcher_direct.py /absolute/path/to/Inkypaint-or-inkypaint
No game, credentials, display server, or launcher platform plugin is required.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main():
    executable = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="inky-direct-") as temporary:
        base = Path(temporary)
        data = base / "100% data it's β"
        title = "0100C2500FC20000"
        game = data / "recompiled" / title
        (game / (title + "_data") / "exefs").mkdir(parents=True)
        (game / (title + "_code.so")).touch()
        (game / (title + "_data") / "exefs" / "main").touch()
        runtime = base / "runtime"
        runtime.write_text(
            '#!/bin/sh\n[ -z "$INKYPAINT_LAUNCHER" ] || exit 91\n'
            '[ -z "$INKYPAINT_LINKSOL_STDIN" ] || exit 92\n'
            '[ "$(cat)" = "" ] || exit 93\nexit 37\n'
        )
        runtime.chmod(0o755)
        shutil.copy2(runtime, game / title)
        (game / (title + ".ini")).write_text("[Network]\nlinksol=0\n")
        environment = os.environ.copy()
        environment.update(
            CFFIXED_USER_HOME=str(base), HOME=str(base),
            XDG_CONFIG_HOME=str(base / "config"), XDG_DATA_HOME=str(base / "share"),
            XDG_STATE_HOME=str(base / "state"),
            INKYPAINT_RUNTIME=str(runtime), INKYPAINT_LAUNCHER="1", INKYPAINT_LINKSOL_STDIN="1",
            INKYPAINT_DISCORD_APP_ID="", INKYPAINT_DISCORD_APP_ID_RAIDERS="",
            # A QGuiApplication would fail with this deliberately nonexistent platform plugin.
            QT_QPA_PLATFORM="inkypaint-test-no-display",
        )
        environment.pop("DISPLAY", None)
        environment.pop("WAYLAND_DISPLAY", None)
        cases = [
            (["--launch-game", title, "--data-dir", str(data)], 37),
            (["--launch-game", "bad"], 2),
            (["--launch-game", title, "--data-dir", str(base / "missing")], 1),
            (["--launch-game"], 2),
        ]
        for arguments, expected in cases:
            result = subprocess.run([str(executable), *arguments], env=environment, text=True,
                                    capture_output=True, timeout=20)
            if result.returncode != expected:
                raise AssertionError(f"{arguments}: expected {expected}, got {result.returncode}: {result.stderr}")
        print("Windowless entry point: game lifecycle, arguments, missing game, stdin and environment passed")


if __name__ == "__main__":
    main()
