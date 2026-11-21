# SPDX-License-Identifier: GPL-3.0-or-later
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from link_images import STARTUP, Module, function_symbols, link, startup_plan


def symbol(index, name, *, defined=False, bind="GLOBAL", value=0, visibility=0):
    return {
        "index": index, "name": name, "defined": defined, "bind": bind, "value": value,
        "visibility": visibility, "type": "OBJECT", "section": int(defined),
    }


def relocation(kind, offset, index=0, addend=0):
    return {"type": kind, "offset": offset, "sym": index, "addend": addend}


class PrelinkTest(unittest.TestCase):
    def test_nxnative_startup_uses_sdk_then_module_initializers_then_main(self):
        rtld = Module("rtld", 0x1000, 0x1000, {"symbols": [], "dynamic": {"INIT": 0x80}})
        main = Module("main", 0x2000, 0x1000, {
            "symbols": [dict(symbol(0, "nnMain", defined=True, value=0x30), type="FUNC")],
            "dynamic": {"INIT": 0x40},
        })
        sdk = Module("sdk", 0x3000, 0x1000, {
            "symbols": [dict(symbol(i, name, defined=True, value=4 * i), type="FUNC")
                        for i, name in enumerate(STARTUP)],
            "dynamic": {"INIT": 0x80},
        })
        modules = [rtld, main, sdk]
        plan = startup_plan(modules, function_symbols(modules))
        self.assertEqual([name for name, _, _ in plan], [*STARTUP, "DT_INIT", "DT_INIT", "nnMain"])
        self.assertEqual(plan[-3:], [("DT_INIT", "main", 0x40), ("DT_INIT", "sdk", 0x80),
                                     ("nnMain", "main", 0x30)])

    def test_links_cross_module_and_keeps_inputs_unchanged(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            source.mkdir()
            first, second = 0x2000, 0x4000
            inputs = [
                ("main", first,
                 [symbol(0, ""), symbol(1, "public", defined=True, value=0x30)],
                 [], []),
                ("sdk", second,
                 [symbol(0, ""), symbol(1, "public", defined=True, value=0x80),
                  symbol(2, "hidden", defined=True, value=0xa8, visibility=2),
                  symbol(3, "missing", bind="WEAK")],
                 [0], [relocation("ABS64", 8, 1, 4), relocation("GLOB_DAT", 16, 2),
                       relocation("JUMP_SLOT", 24, 3), relocation("RELATIVE", 32, addend=0x20)]),
            ]
            layout = []
            original = struct.pack("<Q", 0x18) + bytes(0x1000 - 8)
            for name, base, symbols, relr, relocations in inputs:
                layout.append({"name": name, "base": base, "size": len(original)})
                info = {"load_base": base, "image_size": len(original), "module_id": "1" * 64,
                        "symbols": symbols, "relr": relr, "relocations": relocations}
                (source / f"{name}.json").write_text(json.dumps(info), encoding="utf-8")
                (source / f"{name}.img").write_bytes(original)
            (source / "layout.json").write_text(json.dumps(layout), encoding="utf-8")

            link(source, root / "linked")
            linked = (root / "linked" / "sdk.img").read_bytes()
            self.assertEqual(struct.unpack_from("<5Q", linked),
                             (second + 0x18, first + 0x34, second + 0xa8, 0, second + 0x20))
            self.assertEqual((source / "sdk.img").read_bytes(), original)

            info["symbols"][3]["bind"] = "GLOBAL"
            (source / "sdk.json").write_text(json.dumps(info), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "unresolved import 'missing'"):
                link(source, root / "failed")
            self.assertFalse((root / "failed").exists())


if __name__ == "__main__":
    unittest.main()
