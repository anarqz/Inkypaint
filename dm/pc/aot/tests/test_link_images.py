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
        self.assertEqual(plan[-3:], [("DT_INIT", "sdk", 0x80), ("DT_INIT", "main", 0x40),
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

            # Horizon rtld semantics for code mods: allow_unresolved binds missing GLOBAL symbols to 0.
            link(source, root / "linked-mod", allow_unresolved=True)
            linked_mod = (root / "linked-mod" / "sdk.img").read_bytes()
            self.assertEqual(struct.unpack_from("<5Q", linked_mod),
                             (second + 0x18, first + 0x34, second + 0xa8, 0, second + 0x20))

    def test_populates_rtld_module_object_circular_list(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            source.mkdir()
            img_main = bytearray(0x1000)
            img_sdk = bytearray(0x1000)
            # Put a valid SysV DT_HASH at 0x200 (nbucket=2, nchain=3) in sdk.
            struct.pack_into("<II", img_sdk, 0x200, 2, 3)
            specs = [
                ("main", 0x2000, img_main, {"module_object": 0x400, "dynamic": 0x100},
                 {"JMPREL": 0x120, "PLTRELSZ": 0x30, "PLTREL": 7, "STRTAB": 0x150, "SYMTAB": 0x180}),
                ("sdk", 0x4000, img_sdk, {"module_object": 0x500, "dynamic": 0x140},
                 {"JMPREL": 0x160, "PLTRELSZ": 0x18, "PLTREL": 7, "STRTAB": 0x190, "SYMTAB": 0x1c0, "HASH": 0x200}),
            ]
            layout = []
            for name, base, img, mod0, dyn in specs:
                layout.append({"name": name, "base": base, "size": len(img)})
                info = {
                    "load_base": base, "image_size": len(img), "module_id": "2" * 64,
                    "mod0": mod0, "dynamic": dyn,
                    "symbols": [], "relr": [], "relocations": [],
                }
                (source / f"{name}.json").write_text(json.dumps(info), encoding="utf-8")
                (source / f"{name}.img").write_bytes(bytes(img))
            (source / "layout.json").write_text(json.dumps(layout), encoding="utf-8")

            link(source, root / "linked")
            lm = (root / "linked" / "main.img").read_bytes()
            ls = (root / "linked" / "sdk.img").read_bytes()
            # main's ModuleObject at 0x400 links to sdk's ModuleObject (0x4500) as both next & prev.
            m_next, m_prev, m_jmprel = struct.unpack_from("<3Q", lm, 0x400)
            m_base = struct.unpack_from("<Q", lm, 0x428)[0]
            self.assertEqual((m_next, m_prev, m_jmprel, m_base), (0x4500, 0x4500, 0x2120, 0x2000))
            self.assertEqual(lm[0x400 + 0xc3] & 0x02, 0x02)
            # sdk's ModuleObject at 0x500 links back to main's (0x2400) and has DT_HASH fields populated.
            s_next, s_prev = struct.unpack_from("<2Q", ls, 0x500)
            s_buckets, s_chains = struct.unpack_from("<2Q", ls, 0x550)
            s_nchain, s_nbucket = struct.unpack_from("<2Q", ls, 0x5a0)
            self.assertEqual((s_next, s_prev), (0x2400, 0x2400))
            self.assertEqual((s_buckets, s_chains, s_nchain, s_nbucket), (0x4208, 0x4210, 3, 2))

    def test_startup_plan_falls_back_to_init_array_when_dt_init_absent(self):
        rtld = Module("rtld", 0x1000, 0x1000, {"symbols": [], "dynamic": {"INIT": 0x80}})
        main = Module("main", 0x2000, 0x1000, {
            "symbols": [dict(symbol(0, "nnMain", defined=True, value=0x30), type="FUNC")],
            "dynamic": {"INIT": 0x40},
        })
        subsdk0 = Module("subsdk0", 0x3000, 0x1000, {
            "symbols": [dict(symbol(i, name, defined=True, value=4 * i), type="FUNC")
                        for i, name in enumerate(STARTUP)],
            "dynamic": {"INIT": 0x80},
        })
        mod_sdk = Module("sdk", 0x4000, 0x1000, {
            "symbols": [],
            "dynamic": {},
            "init_array": [0x100, 0x200],
        })
        modules = [rtld, main, subsdk0, mod_sdk]
        plan = startup_plan(modules, function_symbols(modules))
        self.assertEqual(plan[-5:], [
            ("DT_INIT_ARRAY", "sdk", 0x100),
            ("DT_INIT_ARRAY", "sdk", 0x200),
            ("DT_INIT", "subsdk0", 0x80),
            ("DT_INIT", "main", 0x40),
            ("nnMain", "main", 0x30),
        ])

    def test_funcs_discovers_interleaved_adrp_add_code_pointers(self):
        import funcs

        # Build a 3-page .text where pc=0x0000 interleaves:
        #   adrp x1, #0x1000     (page +1 -> 0x1000)
        #   adrp x0, #0x2000     (interleaved! page +2 -> 0x2000)
        #   add  x1, x1, #0x400  (-> 0x1400, callback address)
        #   add  x0, x0, #0x080  (-> 0x2080)
        def adrp(rd, page_delta):
            imm = page_delta & 0x1FFFFF
            immlo = imm & 3
            immhi = (imm >> 2) & 0x7FFFF
            return 0x90000000 | (immlo << 29) | (immhi << 5) | rd

        def add_imm(rd, rn, imm12):
            return 0x91000000 | ((imm12 & 0xFFF) << 10) | (rn << 5) | rd

        img = bytearray(0x3000)
        struct.pack_into("<4I", img, 0,
            adrp(1, 1),
            adrp(0, 2),
            add_imm(1, 1, 0x400),
            add_imm(0, 0, 0x080),
        )
        info = {"relr": [], "relocations": []}
        ptrs, _ = funcs.code_targets(info, bytes(img), 0, 0x3000)
        self.assertIn(0x1400, ptrs)
        self.assertIn(0x2080, ptrs)

    def test_funcs_skips_adr_jump_table_base_but_keeps_ordinary_adr(self):
        import funcs

        def adr(rd, delta):
            imm = delta & 0x1FFFFF
            immlo = imm & 3
            immhi = (imm >> 2) & 0x7FFFF
            return 0x10000000 | (immlo << 29) | (immhi << 5) | rd

        # At 0x00: adr x0, +0x0c (-> 0x0c, jump-table base immediately after br x1 at 0x08)
        # At 0x04: add x1, x0, w1, sxtb #2  (0x8b218001)
        # At 0x08: br  x1                   (0xd61f0020)
        # At 0x0c: ret                      (0xd65f03c0)
        # At 0x20: adr x2, +0x40 (-> 0x60, ordinary function pointer)
        # At 0x24: ret                      (0xd65f03c0)
        img = bytearray(0x100)
        struct.pack_into("<4I", img, 0x00, adr(0, 0x0c), 0x8b218001, 0xd61f0020, 0xd65f03c0)
        struct.pack_into("<2I", img, 0x20, adr(2, 0x40), 0xd65f03c0)
        ptrs, _ = funcs.code_targets({"relr": [], "relocations": []}, bytes(img), 0, 0x100)
        self.assertNotIn(0x0c, ptrs)
        self.assertIn(0x60, ptrs)

    def test_populates_nn_ro_autoload_list_sentinels(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "source"
            source.mkdir()
            img_rtld = bytearray(0x6000)
            img_main = bytearray(0x2000)
            img_subsdk0 = bytearray(0x2000)
            img_sdk = bytearray(0x2000)
            specs = [
                ("rtld", 0x8000000, img_rtld, {"module_object": 0x1000, "dynamic": 0x400, "bss_end": 0x5118},
                 {}, []),
                ("main", 0x8200000, img_main, {"module_object": 0x800, "dynamic": 0x200},
                 {}, []),
                ("subsdk0", 0xe600000, img_subsdk0, {"module_object": 0x900, "dynamic": 0x200},
                 {}, [
                     symbol(0, ""),
                     symbol(1, "_ZN2nn2ro6detail15g_pAutoLoadListE", defined=True, value=0x1100),
                     symbol(2, "_ZN2nn2ro6detail17g_pManualLoadListE", defined=True, value=0x1108),
                 ]),
                ("sdk", 0xf400000, img_sdk, {"module_object": 0xa00, "dynamic": 0x200},
                 {}, []),
            ]
            layout = []
            for name, base, img, mod0, dyn, syms in specs:
                layout.append({"name": name, "base": base, "size": len(img)})
                info = {
                    "load_base": base, "image_size": len(img), "module_id": "3" * 64,
                    "mod0": mod0, "dynamic": dyn,
                    "symbols": syms, "relr": [], "relocations": [],
                }
                (source / f"{name}.json").write_text(json.dumps(info), encoding="utf-8")
                (source / f"{name}.img").write_bytes(bytes(img))
            (source / "layout.json").write_text(json.dumps(layout), encoding="utf-8")

            link(source, root / "linked")
            l_rtld = (root / "linked" / "rtld.img").read_bytes()
            l_main = (root / "linked" / "main.img").read_bytes()
            l_sub = (root / "linked" / "subsdk0.img").read_bytes()
            l_sdk = (root / "linked" / "sdk.img").read_bytes()

            auto_ptr, manual_ptr = struct.unpack_from("<2Q", l_sub, 0x1100)
            self.assertEqual(auto_ptr, 0x8005200)
            self.assertEqual(manual_ptr, 0x8005300)

            # Verify sentinel module_base == 0 and circular linking through all 4 ModuleObjects.
            auto_next, auto_prev = struct.unpack_from("<2Q", l_rtld, 0x5200)
            auto_base = struct.unpack_from("<Q", l_rtld, 0x5228)[0]
            self.assertEqual(auto_base, 0)
            self.assertEqual(auto_next, 0x8001000)
            self.assertEqual(auto_prev, 0xf400a00)
            man_next, man_prev = struct.unpack_from("<2Q", l_rtld, 0x5300)
            self.assertEqual((man_next, man_prev), (0x8005300, 0x8005300))

            # Verify ModuleObject +0xB8 holds module size and prev/next chain is consistent.
            self.assertEqual(struct.unpack_from("<Q", l_main, 0x800 + 0xb8)[0], 0x2000)
            self.assertEqual(struct.unpack_from("<2Q", l_sdk, 0xa00), (0x8005200, 0xe600900))


if __name__ == "__main__":
    unittest.main()
