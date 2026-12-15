#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
"""Build an inkypaint icon pack from PNGs.

The runtime loads a pack from <statedir>/icon-packs/<name>/. A pack has a pack.txt,
glyph-<label>.rgba files for the picture font, and widget-<w>x<h>.astc files for the
ASTC 4x4 sRGB widget textures (the prompt bases, the stick crosses and the tapes).

Usage:
    tools/icon_pack.py SRC OUT [--cell 100] [--astcenc PATH]

SRC/glyphs/A.png, SRC/glyphs/PLUS.png, ...   scaled to CELL by CELL, RGBA
SRC/keys/A.png, SRC/keys/PLUS.png, ...       100 by 90 ASTC, one image for each prompt control
SRC/art/TAB.png, SRC/art/Q.png, ...          100 by 90 ASTC, chosen by the key bound to a control
SRC/widgets/100x90.png, ...                  the file stem is the texture size
SRC/labels.txt                               one "control text" per line, for the prompt letter

The + and - buttons are named PLUS and MINUS in the source and in the pack.
A `keys/<control>.png` entry becomes `key <control> key-<control>.astc` in pack.txt.
A missing glyph, key, label or widget keeps the game's own art.

Tools: ImageMagick (magick) and astcenc. Use original art only: nothing taken from
the game files may go into a pack that is committed or shared.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

GLYPH_NAME = re.compile(r"^[A-Za-z0-9_+-]+$")
SIZE_NAME = re.compile(r"^(\d+)x(\d+)$")


CONTROLS = {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "PLUS", "MINUS"}


def run(args):
    try:
        subprocess.run(args, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    except FileNotFoundError:
        sys.exit(f"icon_pack: {args[0]} is not on PATH")
    except subprocess.CalledProcessError as e:
        sys.exit(f"icon_pack: {' '.join(args)} failed: {e.stderr.decode('utf-8', 'replace').strip()}")


def place(src, png, w, h):
    """Fit the source into a w by h canvas, centered, transparent where it is smaller."""
    run(["magick", src, "-resize", f"{w}x{h}", "-background", "none", "-gravity", "center",
         "-extent", f"{w}x{h}", png])


def to_astc(astcenc, png, out):
    run([astcenc, "-cs", png, out, "4x4", "-medium"])


def glyphs(src, out, cell):
    folder = os.path.join(src, "glyphs")
    if not os.path.isdir(folder):
        return 0
    count = 0
    for name in sorted(os.listdir(folder)):
        stem, ext = os.path.splitext(name)
        if ext.lower() != ".png" or not GLYPH_NAME.match(stem):
            continue
        run(["magick", os.path.join(folder, name), "-resize", f"{cell}x{cell}!", "-depth", "8",
             f"rgba:{os.path.join(out, 'glyph-' + stem + '.rgba')}"])
        count += 1
        print(f"glyph  {stem} -> {cell}x{cell} RGBA")
    return count


def keys(src, out, astcenc):
    folder = os.path.join(src, "keys")
    if not os.path.isdir(folder):
        return 0
    count = 0
    for name in sorted(os.listdir(folder)):
        stem, ext = os.path.splitext(name)
        if ext.lower() != ".png" or stem not in CONTROLS:
            continue
        with tempfile.TemporaryDirectory() as tmp:
            png = os.path.join(tmp, stem + ".png")
            place(os.path.join(folder, name), png, 100, 90)
            to_astc(astcenc, png, os.path.join(out, "key-" + stem + ".astc"))
        count += 1
        print(f"key    {stem} -> 100x90 ASTC 4x4 sRGB")
    return count


def solid_box(path):
    """The solid key cap's box in a source PNG: alpha at 78 percent or more, which leaves out the shadow."""
    out = subprocess.run(["magick", path, "-alpha", "extract", "-threshold", "78%", "-format", "%@", "info:"],
                         check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout.decode()
    m = re.match(r"^(\d+)x(\d+)\+(\d+)\+(\d+)$", out.strip())
    if not m:
        sys.exit(f"icon_pack: no solid cap in {path}")
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)))


def arts(src, out, astcenc, size, height):
    """Fit every cap to the same square, or give every cap the same solid height and its natural width."""
    folder = os.path.join(src, "art")
    if not os.path.isdir(folder):
        return {}
    widths = {}
    for name in sorted(os.listdir(folder)):
        stem, ext = os.path.splitext(name)
        if ext.lower() != ".png" or not GLYPH_NAME.match(stem) or len(stem) > 7:
            continue
        path = os.path.join(folder, name)
        w, h, x, y = solid_box(path)
        full = subprocess.run(["magick", "identify", "-format", "%w %h", path], check=True,
                              stdout=subprocess.PIPE).stdout.decode().split()
        iw, ih = int(full[0]), int(full[1])
        margin = max(6, max(w, h) // 8)  # keep some of the drop shadow around the cap
        x0, y0 = max(0, x - margin), max(0, y - margin)
        x1, y1 = min(iw, x + w + margin), min(ih, y + h + margin)
        cw, ch = x1 - x0, y1 - y0
        scale = height / h if height else size / max(w, h)
        if cw * scale > 96:  # a wide key still fits the slot
            scale = 96 / cw
        with tempfile.TemporaryDirectory() as tmp:
            png = os.path.join(tmp, stem + ".png")
            run(["magick", path, "-crop", f"{cw}x{ch}+{x0}+{y0}", "+repage", "-resize",
                 f"{max(1, round(cw * scale))}x{max(1, round(ch * scale))}", "-background", "none",
                 "-gravity", "center", "-extent", "100x90", png])
            to_astc(astcenc, png, os.path.join(out, "art-" + stem + ".astc"))
        widths[stem] = round(w * scale)
        print(f"art    {stem} -> cap {round(w * scale)}x{round(h * scale)} on 100x90")
    return widths


def widgets(src, out, astcenc):
    folder = os.path.join(src, "widgets")
    if not os.path.isdir(folder):
        return 0
    count = 0
    for name in sorted(os.listdir(folder)):
        stem, ext = os.path.splitext(name)
        m = SIZE_NAME.match(stem)
        if ext.lower() != ".png" or not m:
            continue
        w, h = int(m.group(1)), int(m.group(2))
        if w < 4 or h < 4:
            continue
        with tempfile.TemporaryDirectory() as tmp:
            png = os.path.join(tmp, stem + ".png")
            place(os.path.join(folder, name), png, w, h)
            to_astc(astcenc, png, os.path.join(out, "widget-" + stem + ".astc"))
        count += 1
        print(f"widget {stem} -> {w}x{h} ASTC 4x4 sRGB")
    return count


def labels(src):
    path = os.path.join(src, "labels.txt")
    if not os.path.isfile(path):
        return []
    lines = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            if line == "keyboard":
                lines.append("labels keyboard")
                print("label  the game's bound keys")
                continue
            if line == "pad":
                lines.append("buttons pad")
                print("label  the controller's buttons")
                continue
            parts = line.split(None, 1)
            if len(parts) != 2 or parts[0] not in CONTROLS:
                print(f"label  skipped: {line}")
                continue
            lines.append(f"label {parts[0]} {parts[1]}")
            print(f"label  {parts[0]} -> {parts[1]}")
    return lines


def main():
    ap = argparse.ArgumentParser(description="build an inkypaint icon pack from PNGs")
    ap.add_argument("src", help="source folder with glyphs/ and widgets/")
    ap.add_argument("out", help="pack folder, for example <statedir>/icon-packs/myset")
    ap.add_argument("--cell", type=int, default=100, help="glyph cell size (100 for 0100, 200 for 0400)")
    ap.add_argument("--astcenc", default=os.environ.get("ASTCENC", "astcenc"), help="the astcenc program")
    ap.add_argument("--art-size", type=int, default=46, help="side of the square every key cap fits in on the 100x90 slot")
    ap.add_argument("--art-height", type=int, default=0, help="give every cap this solid height instead of a square")
    args = ap.parse_args()

    if shutil.which("magick") is None:
        sys.exit("icon_pack: ImageMagick's magick is not on PATH")
    if shutil.which(args.astcenc) is None:
        sys.exit(f"icon_pack: {args.astcenc} is not on PATH (or pass --astcenc)")

    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)
    line = []
    n = glyphs(args.src, out, args.cell)
    if n:
        for name in sorted(os.listdir(out)):
            if name.startswith("glyph-") and name.endswith(".rgba"):
                line.append(f"glyph {name[6:-5]} {name}")
    n = keys(args.src, out, args.astcenc)
    if n:
        for control in sorted(CONTROLS):
            name = "key-" + control + ".astc"
            if os.path.isfile(os.path.join(out, name)):
                line.append(f"key {control} {name}")
    widths = arts(args.src, out, args.astcenc, args.art_size, args.art_height)
    for stem in sorted(widths):
        line.append(f"art {stem} art-{stem}.astc {widths[stem]}")
    n = widgets(args.src, out, args.astcenc)
    if n:
        for name in sorted(os.listdir(out)):
            if name.startswith("widget-") and name.endswith(".astc"):
                size = name[7:-5]
                m = SIZE_NAME.match(size)
                if m:
                    line.append(f"widget {m.group(1)} {m.group(2)} {name}")
    line += labels(args.src)
    with open(os.path.join(out, "pack.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(line) + "\n")
    print(f"wrote {os.path.join(out, 'pack.txt')} ({len(line)} entries)")


if __name__ == "__main__":
    main()
