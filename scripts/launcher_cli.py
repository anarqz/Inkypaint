#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sets up and starts the game without a window of its own, for game libraries (recomplauncher.json).

    launcher_cli.py setup --data DIR [--game=FILE --update=FILE --keys=FILE]
    launcher_cli.py play  --data DIR [--plugin MOD]...

`setup` runs prepare_pc_title.py and says how far it is as `progress <0..1> <text>`, and which file is wrong as
`wrong-input <id> <reason>`. Without the three files it builds again from what it unpacked before.

`play` starts the game with the settings in DIR/inkypaint.ini, by the names the launcher app gives them. --plugin lets a
mod in DIR/mods run code of its own (dm/pc/PLUGINS.md). With the launcher app in the package, the app starts the game: it
stays without a window and draws the overlay (Shift+Tab). `inkypaint.exe --library DIR [--allow-mod MOD]...` opens its window
on the same folder.

DIR has everything that is the player's: work/ (the unpacked and built game), save/, mods/, logs/, inkypaint.ini
and launcher/ (the launcher app's own preferences).
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

SCRIPT_DIR = Path(__file__).resolve().parent
INSTALL = SCRIPT_DIR.parents[1]
TITLE_ID = "0100C2500FC20000"
EXE = ".exe" if sys.platform == "win32" else ""
# The first 20 bytes of the build id of `main`: what the runtime has a profile for.
BUILDS = {"90550d9101b015325e1a1c2d4195adb462422d52": "12.0.1", "28c4287aee36f7499da60f3e68b54c70da382d75": "11.3.0"}
SETUP_BYTES = 30 << 30
REBUILD_BYTES = 8 << 30

# Setting in inkypaint.ini, the runtime's variable, the value without one: as src/launcher-qt does it.
SETTINGS = (
    ("fullscreen", "DM_PC_FULLSCREEN", "0"),
    ("aspect_mode", "DM_PC_ASPECT_MODE", "dynamic"),
    ("fps_limit", "DM_PC_FPS", "60"),
    ("perf_overlay", "DM_PC_PERF_HUD", "0"),
    ("vsync", "DM_PC_VSYNC", "1"),
    ("presentation_filter", "DM_PC_PRESENT_FILTER", "1"),
    ("tv_resolution", "DM_PC_TV_RESOLUTION", "1080p"),
    ("shadows", "DM_PC_SHADOWS", "1"),
    ("shadow_map_scale", "DM_PC_SHADOW_MAP_SCALE", "1"),
    ("shadow_cascades", "DM_PC_SHADOW_CASCADES", "0"),
    ("bloom", "DM_PC_BLOOM", "1"),
    ("anti_aliasing", "DM_PC_ANTI_ALIASING", "1"),
    ("depth_of_field", "DM_PC_DOF", "1"),
    ("lens_flares", "DM_PC_LENS_FLARES", "1"),
    ("field_env_effects", "DM_PC_ENV_FX", "1"),
    ("vignette", "DM_PC_VIGNETTE", "1"),
    ("fog", "DM_PC_FOG", "1"),
    ("lod_scale", "DM_PC_LOD_SCALE", "1"),
    ("anisotropy", "DM_PC_ANISOTROPY", "0"),
    ("texture_lod_bias", "DM_PC_TEX_LOD_BIAS", "0"),
    ("operation_mode", "DM_OPMODE", "1"),
    ("language", "DM_LANG", "en-US"),
    ("icon_pack", "DM_ICON_PACK", "0"),
    ("icon_pack_follow", "DM_ICON_PACK_FOLLOW", "1"),
    ("nickname", "DM_NICK", "Player"),
)


class Refused(Exception):
    """A file the player picked cannot be used."""

    def __init__(self, which: str, why: str):
        super().__init__(why)
        self.which = which


def say(text: str) -> None:
    print(text, flush=True)


def read_settings(path: Path) -> dict[str, str]:
    """key=value lines, in whatever section."""
    values: dict[str, str] = {}
    try:
        lines = path.read_text(encoding="utf-8-sig", errors="replace").splitlines()
    except OSError:
        return values
    for line in lines:
        key, equals, value = line.partition("=")
        if equals and not line.lstrip().startswith(("#", ";", "[")):
            values[key.strip()] = value.strip()
    return values


def jobs() -> int:
    """As many compilers at once as the free memory has room for: the generated files take up to 1.5 GB each."""
    threads = max(1, os.cpu_count() or 4)
    free = 0
    if sys.platform == "win32":
        import ctypes

        class MemoryStatus(ctypes.Structure):
            _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong),
                        *((n, ctypes.c_ulonglong) for n in ("total", "free", "total_page", "free_page", "total_virtual",
                                                            "free_virtual", "free_extended"))]

        status = MemoryStatus(length=ctypes.sizeof(MemoryStatus))
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            free = status.free
    return max(1, min(threads, int(free / (1.5 * (1 << 30))))) if free else min(4, threads)


def build_id(main: Path) -> str:
    try:
        with main.open("rb") as f:
            head = f.read(0x60)
    except OSError:
        return ""
    return head[0x40:0x54].hex() if head[:4] == b"NSO0" and len(head) == 0x60 else ""


def check_update(main: Path) -> None:
    if (got := build_id(main)) not in BUILDS:
        raise Refused("update", f"Pick update 12.0.1. What was unpacked is another version (build {got[:8] or 'unknown'}).")


class Progress:
    """Turns the events of prepare_pc_title.py into progress lines that never go back."""

    def __init__(self):
        self.at = 0.0
        self.text = ""

    def tell(self, at: float, text: str) -> None:
        self.at = max(self.at, min(1.0, at))
        if text != self.text or at >= 1.0:
            self.text = text
            say(f"progress {self.at:.3f} {text}")

    def log(self, line: str) -> None:
        if m := re.match(r"\[(\d+)/(\d+)\]", line):
            done, total = int(m[1]), int(m[2])
            if total:
                self.tell(0.20 + 0.40 * min(1.0, done / total), f"Building the game ({done} of {total})")
        elif m := re.fullmatch(r"([\d,]+)/([\d,]+)", line.strip()):
            done, total = (int(n.replace(",", "")) for n in m.groups())
            if total >= 1000:
                self.tell(0.12 + 0.08 * min(1.0, done / total), f"Translating the game's code ({m[1]} of {m[2]})")


def setup(a: argparse.Namespace) -> int:
    data = a.data.resolve()
    work, ready = data / "work", data / "setup-complete"
    ready.unlink(missing_ok=True)
    work.mkdir(parents=True, exist_ok=True)
    main = work / "extract" / "ExeFS" / "main"
    unpacked = main.is_file() and (work / "extract" / "RomFS.img").is_file()

    cmd = [sys.executable, str(SCRIPT_DIR / "prepare_pc_title.py"), "--work-dir", str(work), "--progress", "json",
           "--jobs", str(a.jobs or jobs()), "--skip-prewarm"]
    if a.game:
        picked = {"game": a.game, "update": a.update, "prod_keys": a.keys}
        for which, file in picked.items():
            if not file or not file.is_file():
                raise Refused(which, "This file is needed, and it is not there.")
        cmd += ["--base", str(a.game.resolve()), "--update", str(a.update.resolve()), "--keys", str(a.keys.resolve())]
    elif unpacked:
        cmd += ["--recompile-only"]
        if any((work / "pc-spv-light").glob("*.spv")):
            cmd += ["--skip-shaders"]
    else:
        raise Refused("game", "Nothing is unpacked yet: pick the game, its update and prod.keys.")
    need = SETUP_BYTES if a.game else REBUILD_BYTES
    if (free := shutil.disk_usage(work).free) < need:
        raise RuntimeError(f"The setup needs {need >> 30} GB of free space, and there are {free >> 30} GB.")

    shown, last_error = Progress(), ""
    shown.tell(0.01, "Starting")
    (data / "logs").mkdir(exist_ok=True)
    with (data / "logs" / "setup.log").open("w", encoding="utf-8") as log:
        child = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                 text=True, encoding="utf-8", errors="replace")
        try:
            for raw in child.stdout:
                line = raw.rstrip()
                try:
                    event = json.loads(line) if line.startswith("{") else {"ev": "log", "msg": line}
                except ValueError:
                    event = {"ev": "log", "msg": line}
                kind, message = event.get("ev"), str(event.get("msg") or "")
                log.write(message or line)
                log.write("\n")
                if kind == "stage":
                    if event.get("k", 0) >= 2:
                        check_update(main)
                    # The second stage is the long one: how far it is comes from its lines in the log.
                    at = 0.12 if event.get("k") == 2 else event.get("frac") or 0.0
                    shown.tell(at, event.get("detail") or event.get("name") or "")
                elif kind == "log":
                    shown.log(message)
                elif kind in ("error", "damaged"):
                    last_error = message or last_error
                    if kind == "damaged":
                        raise Refused("game", f"{event.get('count')} files in it are damaged. Dump the game again.")
        finally:
            if child.poll() is None and sys.exc_info()[0]:
                child.kill()
            code = child.wait()
    if code:
        raise RuntimeError(last_error or f"The setup ended with code {code}. logs/setup.log has the whole of it.")
    (data / "mods").mkdir(exist_ok=True)
    ready.write_text(BUILDS[build_id(main)] + "\n", encoding="utf-8")
    shown.tell(1.0, "Ready to play")
    return 0


def play_environment(data: Path, plugins: list[str]) -> dict[str, str]:
    work, settings = data / "work", read_settings(data / "inkypaint.ini")
    env = os.environ.copy()
    env.update({
        "DM_ROMFS": str(work / "extract" / "RomFS.img"),
        "DM_PC_SHADER_DIR": str(work / "pc-spv-light"),
        "DM_PC_PIPELINE_CACHE": str(work / "pc" / "vk-pipeline-win.cache"),
        "DM_PC_ASYNC_PIPELINES": "1",
        "DM_PC_WINDOW": "1",
        "DM_SAVE": str(data / "save"),
        "DM_MODS_DIR": str(data / "mods"),
        "DM_WORK_DIR": str(work),
        "DM_TITLE_ID": TITLE_ID,
        "DM_PC_SETTINGS_INI": str(data / "inkypaint.ini"),
        "DM_ICON_PACKS_DIR": str(INSTALL / "icon-packs"),
    })
    translator = INSTALL / "tools" / f"dmsh_xlate{EXE}"
    if translator.is_file():
        env["DM_PC_DMSH_XLATE"] = str(translator)
    for key, variable, usual in SETTINGS:
        env[variable] = settings.get(key) or usual
    if plugins:
        env["DM_PLUGINS"] = ",".join(plugins)
    # Without an account the game stays offline, unless a plugin takes it online.
    env.pop("INKYPAINT_GRID0_STDIN", None)
    return env


def play(a: argparse.Namespace) -> int:
    data = a.data.resolve()
    work = data / "work"
    runner = work / "pc" / "build" / "aot" / f"inkypaint-aot-run{EXE}"
    if not runner.is_file():
        raise RuntimeError("The game is not set up yet.")
    for folder in ("save", "mods", "logs"):
        (data / folder).mkdir(exist_ok=True)
    log = data / "logs" / "game.log"
    app = INSTALL / f"inkypaint{EXE}"
    if app.is_file():
        began = time.time()
        code = subprocess.run([str(app), "--library", str(data), "--play", *(f"--allow-mod={mod}" for mod in a.plugin)],
                              cwd=INSTALL, stdin=subprocess.DEVNULL).returncode
        # An app that did not get as far as the game's log does not keep anyone from playing: then without its overlay.
        if not code or (log.is_file() and log.stat().st_mtime >= began - 2):
            return code
        say(f"The launcher app ended with code {code}. The game starts without its overlay.")
    if log.is_file():
        log.replace(log.with_name("game-before.log"))
    with log.open("w", encoding="utf-8") as out:
        return subprocess.run(
            [str(runner), str(work / "pc" / "linked"), "--boot", str(work / "profile" / TITLE_ID / "game.tsv")],
            cwd=work, env=play_environment(data, a.plugin), stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT,
        ).returncode


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parts = parser.add_subparsers(dest="command", required=True)
    s = parts.add_parser("setup")
    s.add_argument("--game", type=Path)
    s.add_argument("--update", type=Path)
    s.add_argument("--keys", type=Path)
    s.add_argument("--jobs", type=int, default=0)
    p = parts.add_parser("play")
    p.add_argument("--plugin", action="append", default=[], metavar="MOD")
    for each in (s, p):
        each.add_argument("--data", type=Path, required=True)
    a = parser.parse_args()
    try:
        return setup(a) if a.command == "setup" else play(a)
    except Refused as e:
        say(f"wrong-input {e.which} {e}")
        return 2
    except (OSError, RuntimeError) as e:
        say(f"error: {e}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
