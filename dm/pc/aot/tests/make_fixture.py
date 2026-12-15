# SPDX-License-Identifier: GPL-3.0-or-later
"""Write a synthetic module for the AArch64-to-C++ smoke test."""
import json
import struct
import sys
from pathlib import Path

output = Path(sys.argv[1])
output.mkdir(parents=True, exist_ok=True)
instructions = (
    0xD2800500,  # mov x0, #40
    0xD63F0060,  # blr x3
    0x94000007,  # bl to the leaf-return entry at 0x24
    0xF9000040,  # str x0, [x2]
    0xF9400041,  # ldr x1, [x2]
    0xD40000E1,  # svc #7
    0xD65F03C0,  # ret
    0x91000800,  # add x0, x0, #2
    0xD65F03C0,  # ret
    0xD65F03C0,  # shared leaf return
)
data = struct.pack("<10I", *instructions)
(output / "fixture.img").write_bytes(data)
(output / "fixture.json").write_text(
    json.dumps({"segments": [{"name": "text", "addr": 0, "size": len(data)}]}),
    encoding="utf-8",
)
(output / "fixture.funcs.json").write_text(
    json.dumps([{"addr": 0, "size": 28}, {"addr": 28, "size": 8}, {"addr": 36, "size": 4}]),
    encoding="utf-8",
)

# DMROMFS1 fixture containing one file, data/test.
payload = b"inkypaint"
entry = struct.Struct("<QQIHBB")
index = b"".join((entry.pack(1, 1, 0, 0, 0, 0),
                  entry.pack(2, 1, 0, 4, 0, 0),
                  entry.pack(32, len(payload), 4, 4, 1, 0), b"datatest"))
header = struct.pack("<8sQQQ", b"DMROMFS1", 32 + len(payload), len(index), 3)
(output / "romfs.img").write_bytes(header + payload + index)
