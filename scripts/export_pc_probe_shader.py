#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Export the Splatoon 3 11.3.0 passthrough fragment for the Vulkan probe."""

import argparse
import hashlib
import json
import mmap
from pathlib import Path
import struct
import subprocess
import tempfile


KEY = "74c5833986481a9b"
RECORD = b"BTCDBTCD"
CONTROL = bytes.fromhex("34127698")
DEFAULT_TRANSLATOR = Path(__file__).resolve().parents[1] / "dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate"


def read_shader(package):
    # shader_split.py puts the control hash at record + 8 and the code at + 0x38.
    marker = RECORD + bytes.fromhex(KEY)
    with package.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        start = data.find(marker)
        if start < 0:
            raise ValueError(f"{package} does not contain the Splatoon 3 11.3.0 probe shader")
        end = data.find(RECORD, start + len(marker))
        if end < 0:
            end = len(data)
        code = start + 0x38
        size, code_size = struct.unpack_from("<2I", data, start + 0x28)
        control = code + code_size
        if code_size < 0x80 or size != 0x880 or control + size != end or data[control:control + 4] != CONTROL:
            raise ValueError("Invalid probe shader record")
        if hashlib.sha256(data[control:end] + data[code:control]).hexdigest()[:16] != KEY:
            raise ValueError("Probe shader record hash does not match")
        constants, code_end = struct.unpack_from("<2I", data, control + 0x700)
        if not 0 <= constants <= code_end <= control - code:
            raise ValueError("Invalid probe shader constant range")
        # The fragment has a 0x30-byte outer header before its Maxwell shader header.
        return data[code + 0x30:control], data[code + constants:code + code_end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path, help="shader/pkg/ps_lib.bin from a local Splatoon 3 11.3.0 build")
    parser.add_argument("output", type=Path, help="destination .spv file")
    parser.add_argument("--translator", type=Path, default=DEFAULT_TRANSLATOR, help="path to dmsh_xlate")
    args = parser.parse_args()
    try:
        code, constants = read_shader(args.package)
        with tempfile.TemporaryDirectory(prefix="inkypaint-vk-") as directory:
            work = Path(directory)
            binary = work / "probe.bin"
            binary.write_bytes(code)
            job = {
                "key": KEY, "stage": "ps", "code": str(binary),
                "tex": {}, "img": {}, "attr": {}, "fout": {},
                "c1": constants.hex(), "debug": False, "reduced": True,
            }
            jobs = work / "jobs.json"
            jobs.write_text(json.dumps([job]), encoding="utf-8")
            subprocess.run([args.translator.resolve(), jobs, work], check=True)
            shader = work / f"{KEY}.spv"
            args.output.write_bytes(shader.read_bytes())
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")
    print(f"Wrote {args.output}")


if __name__ == "__main__":
    main()
