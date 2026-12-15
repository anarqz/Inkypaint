# SPDX-License-Identifier: GPL-3.0-or-later
"""Prelink local NSO images at their guest addresses for the PC AOT host."""
import argparse
import json
import mmap
import re
import shutil
import struct
import tempfile
from dataclasses import dataclass
from pathlib import Path

from bootstrap_overrides import HOST_BOOT_IMPORTS, HOST_BOOT_OVERRIDES

# Runtime-only PLT/indirect overrides (do not require re-lifting existing generated C++).
RUNTIME_FAST_OVERRIDES = (
    "memcpy",
    "memmove",
    "memset",
    "memcmp",
    "strlen",
    "poll",
    "_ZN2nn2fs11MountSdCardEPKc",
    "_ZN2nn2fs19MountSdCardForDebugEPKc",
    "_ZN2nn2fs10RenameFileEPKcS2_",
    "_ZN2nn2fs19MountImageDirectoryEPKcNS0_16ImageDirectoryIdE",
    "_ZN2nn3hid13GetMouseStateEPNS0_10MouseStateE",
    "_ZN2nn3hid32SetSixAxisSensorFusionParametersERKNS0_19SixAxisSensorHandleEff",
    "_ZN2nn3hid6system22BindCaptureButtonEventEPNS_2os15SystemEventTypeENS2_14EventClearModeE",
    "_ZN2nn6fontll18ScalableFontEngine10InitializeEPvj",
    "_ZN2nn6fontll18ScalableFontEngine8FinalizeEv",
    "_ZN2nn6fontll18ScalableFontEngine7SetFontEPc",
    "_ZN2nn6fontll18ScalableFontEngine8SetScaleEiiii",
    "_ZN2nn6fontll18ScalableFontEngine8SetFlagsENS1_5FlagsE",
    "_ZN2nn6fontll18ScalableFontEngine13SetBoldWeightEi",
    "_ZN2nn6fontll18ScalableFontEngine15SetOutlineWidthEt",
    "_ZN2nn6fontll18ScalableFontEngine11SetAutoHintEb",
    "_ZN2nn6fontll18ScalableFontEngine8GetErrorEv",
    "_ZN2nn6fontll18ScalableFontEngine14GetFontMetricsEPNS0_7MetricsE",
    "_ZN2nn6fontll18ScalableFontEngine15CheckGlyphExistEj",
    "_ZN2nn6fontll18ScalableFontEngine15AcquireGlyphmapEjt",
    "_ZN2nn6fontll18ScalableFontEngine13ReleasesGlyphEPv",
    "_ZN2nn6fontll18ScalableFontEngine10GetAdvanceEPsS2_PiS3_jt",
    "_ZN2nn6fontll18ScalableFontEngine10GetKerningEPiS2_jj",
    "_ZN2nn6fontll18ScalableFontEngine22CheckTtfKernTableExistEv",
    "_ZN2nn6fontll18ScalableFontEngine22GetPointerToWorkBufferEv",
    "_ZN2nn6fontll18ScalableFontEngine17AcquireOtfKerningEPKNS0_15OtfKerningTableEjjj",
    "_ZN2nn6fontll18ScalableFontEngine20AcquireRawOtfKerningEPKNS0_15OtfKerningTableEjj",
    "_ZN2nn6fontll18ScalableFontEngine22AcquireOtfKerningFirstEPKNS0_15OtfKerningTableEjj",
    "_ZN2nn6fontll18ScalableFontEngine25AcquireRawOtfKerningFirstEPKNS0_15OtfKerningTableEj",
    "_ZN2nn6fontll18ScalableFontEngine21AcquireOtfKerningLastEPKNS0_15OtfKerningTableEjj",
    "_ZN2nn6fontll18ScalableFontEngine24AcquireRawOtfKerningLastEPKNS0_15OtfKerningTableEj",
)

U64 = struct.Struct("<Q")
MASK = (1 << 64) - 1
PUBLIC = ("GLOBAL", "WEAK", "GNU_UNIQUE")
SHN_ABS = 0xFFF1


@dataclass(frozen=True)
class Module:
    name: str
    base: int
    size: int
    info: dict

    def symbol_address(self, symbol):
        if symbol["section"] == SHN_ABS:
            return symbol["value"]
        return self.base + symbol["value"]


def modules_at(source):
    layout = json.loads((source / "layout.json").read_text(encoding="utf-8"))
    seen = set()
    end = 0
    for row in layout:
        name, base, size = row["name"], row["base"], row["size"]
        if not re.fullmatch(r"[a-zA-Z0-9_]+", name) or name in seen:
            raise ValueError(f"Invalid module name {name!r}")
        if base < end or base % 0x1000 or size <= 0 or base + size > 1 << 39:
            raise ValueError(f"Invalid module range for {name}")
        seen.add(name)
        end = base + size
        info = json.loads((source / f"{name}.json").read_text(encoding="utf-8"))
        if (info["load_base"] != base or info["image_size"] != size or
                not re.fullmatch(r"[0-9a-f]{64}", info["module_id"])):
            raise ValueError(f"Module metadata disagrees with the layout for {name}")
        yield Module(name, base, size, info)


def exported_symbols(modules):
    exports = {}
    for module in modules:
        for symbol in module.info["symbols"]:
            if (symbol["defined"] and symbol["name"] and symbol["visibility"] in (0, 3)
                    and symbol["type"] != "TLS" and symbol["bind"] in PUBLIC):
                exports.setdefault(symbol["name"], module.symbol_address(symbol))
    return exports


def bind_symbol(module, symbol, exports, *, allow_unresolved=False, unresolved=None):
    if symbol["type"] == "TLS":
        raise ValueError(f"{module.name}: TLS symbol {symbol['name']!r} requires a guest TLS layout")
    if symbol["defined"] and (symbol["bind"] not in PUBLIC or symbol["visibility"] != 0):
        return module.symbol_address(symbol)
    if symbol["name"] in exports:
        return exports[symbol["name"]]
    if symbol["defined"]:
        return module.symbol_address(symbol)
    if symbol["bind"] == "WEAK" or symbol["index"] == 0:
        return 0
    if allow_unresolved:
        # Horizon's nnrtld does not abort module relocation when a symbol is absent from
        # loaded modules (e.g. exlaunch/Starlight code mods linked with --allow-shlib-undefined
        # or optional imports from unloaded NSOs like NintendoSDK_movie); bind to 0.
        if unresolved is not None:
            unresolved.add(symbol["name"])
        return 0
    raise ValueError(f"{module.name}: unresolved import {symbol['name']!r}")


def relocate(module, image, exports, *, allow_unresolved=False):
    info = module.info
    unresolved = set()

    def check_slot(offset):
        if offset < 0 or offset > len(image) - U64.size:
            raise ValueError(f"{module.name}: relocation outside image at {offset:#x}")

    for offset in info["relr"]:
        check_slot(offset)
        U64.pack_into(image, offset, (U64.unpack_from(image, offset)[0] + module.base) & MASK)
    symbols = info["symbols"]
    for reloc in info["relocations"]:
        kind, offset = reloc["type"], reloc["offset"]
        if kind == "0":
            continue  # R_AARCH64_NONE
        check_slot(offset)
        if kind == "RELATIVE":
            value = module.base + reloc["addend"]
        elif kind in ("ABS64", "GLOB_DAT", "JUMP_SLOT"):
            index = reloc["sym"]
            if not 0 <= index < len(symbols):
                raise ValueError(f"{module.name}: invalid symbol index {index}")
            value = bind_symbol(
                module, symbols[index], exports,
                allow_unresolved=allow_unresolved, unresolved=unresolved,
            )
            if kind != "JUMP_SLOT":
                value += reloc["addend"]
        else:
            raise ValueError(f"{module.name}: unsupported AArch64 relocation {kind!r} at {offset:#x}")
        U64.pack_into(image, offset, value & MASK)
    return unresolved


# Horizon's rtld runs SDK bootstrap before calling each module's DT_INIT in reverse
# load order (rtld CallInit walks g_AutoLoadList front-to-back: sdk -> subsdk* -> main),
# so SDK / code-mod initializers run before main's DT_INIT calls nn::ro::ProtectRelro.
STARTUP = (
    "_init_libc0", "nnosInitialize", "_init_libc1", "nninitInitializeSdkModule",
    "_ZN2nn2os11SetHostArgcEi", "_ZN2nn2os11SetHostArgvEPPc",
    "nninitStartup", "_init_libc2",
)


def function_symbols(modules):
    symbols = {}
    for module in modules:
        for symbol in module.info["symbols"]:
            if symbol["defined"] and symbol["type"] == "FUNC":
                symbols.setdefault(symbol["name"], (module.name, symbol["value"]))
    return symbols


def startup_plan(modules, symbols):
    if not all(name in symbols for name in (*STARTUP, "nnMain")):
        return []
    plan = [(name, *symbols[name]) for name in STARTUP]
    for module in reversed(modules):
        if module.name == "rtld":
            continue
        offset = module.info.get("dynamic", {}).get("INIT")
        if offset:
            plan.append(("DT_INIT", module.name, offset))
        else:
            for init_fn in module.info.get("init_array", ()):
                if init_fn:
                    plan.append(("DT_INIT_ARRAY", module.name, init_fn))
    plan.append(("nnMain", *symbols["nnMain"]))
    return plan


def module_segment_row(module):
    segs = {s["name"]: s for s in module.info.get("segments", ())}
    text = segs.get("text")
    ro = segs.get("ro")
    data = segs.get("data")
    if not (text and ro and data):
        return None
    ro_addr = ro["addr"]
    data_addr = data["addr"]
    if not (0 < ro_addr <= data_addr <= module.size) or (ro_addr & 0xFFF) or (data_addr & 0xFFF):
        return None
    return f"{module.name}\t{ro_addr:#x}\t{data_addr:#x}\t{module.size:#x}\n"


MODULE_OBJECT_SIZE = 0xD0


def populate_module_object(module, image, prev_addr, next_addr):
    """Populate Horizon's rtld::ModuleObject in the module's .bss (MOD0 +0x18).

    Code mods such as exlaunch/Flexlion walk __nx_module_runtime's circular list
    and read dynamic table pointers, hash tables, and relocation tables from each
    module's rtld::ModuleObject to locate modules, look up symbols, and hook GOT slots.
    """
    mod0 = module.info.get("mod0") or {}
    obj_off = mod0.get("module_object")
    if not isinstance(obj_off, int) or obj_off < 0 or obj_off + MODULE_OBJECT_SIZE > len(image):
        return False

    dyn = module.info.get("dynamic") or {}
    base = module.base

    def put_u64(rel_off, val):
        U64.pack_into(image, obj_off + rel_off, val & MASK)

    def put_u32(rel_off, val):
        struct.pack_into("<I", image, obj_off + rel_off, val & 0xFFFFFFFF)

    def ptr_or_0(tag):
        v = dyn.get(tag)
        return (base + v) if isinstance(v, int) and v else 0

    # Zero the struct first, then fill fields matching Horizon nnrtld (rtld+0x100).
    image[obj_off:obj_off + MODULE_OBJECT_SIZE] = bytes(MODULE_OBJECT_SIZE)
    put_u64(0x00, next_addr)
    put_u64(0x08, prev_addr)
    put_u64(0x10, ptr_or_0("JMPREL"))
    put_u64(0x18, ptr_or_0("RELA") or ptr_or_0("REL"))
    put_u64(0x20, 0)
    put_u64(0x28, base)
    dyn_off = mod0.get("dynamic", 0)
    put_u64(0x30, (base + dyn_off) if dyn_off else 0)
    put_u64(0x38, int(dyn.get("PLTRELSZ", 0) or 0))
    put_u64(0x40, ptr_or_0("INIT"))
    put_u64(0x48, ptr_or_0("FINI"))
    put_u64(0x60, ptr_or_0("STRTAB"))
    put_u64(0x68, ptr_or_0("SYMTAB"))
    put_u64(0x70, int(dyn.get("STRSZ", 0) or 0))
    put_u64(0x78, ptr_or_0("PLTGOT"))
    put_u64(0x80, int(dyn.get("RELASZ", 0) or 0))
    put_u64(0x88, int(dyn.get("RELSZ", 0) or 0))
    put_u64(0x90, int(dyn.get("RELCOUNT", 0) or 0))
    put_u64(0x98, int(dyn.get("RELACOUNT", 0) or 0))
    put_u64(0xB0, int(dyn.get("SONAME", 0) or 0))
    put_u64(0xB8, module.size)

    flags = 0
    if int(dyn.get("PLTREL", 0) or 0) == 7:  # DT_RELA
        flags |= 0x02
    if "BIND_NOW" in dyn or (int(dyn.get("FLAGS", 0) or 0) & 0x08) or (int(dyn.get("FLAGS_1", 0) or 0) & 0x01):
        flags |= 0x04

    gnu_hash_off = dyn.get("GNU_HASH")
    hash_off = dyn.get("HASH")
    if isinstance(gnu_hash_off, int) and gnu_hash_off and gnu_hash_off + 16 <= len(image):
        flags |= 0x10
        bloom_size, bloom_shift = struct.unpack_from("<II", image, gnu_hash_off + 8)
        gnu_hash_addr = base + gnu_hash_off
        put_u64(0x50, gnu_hash_addr + 0x10)
        put_u32(0x58, bloom_size)
        put_u64(0xA0, bloom_shift)
        put_u64(0xA8, gnu_hash_addr)
    elif isinstance(hash_off, int) and hash_off and hash_off + 8 <= len(image):
        nbucket, nchain = struct.unpack_from("<II", image, hash_off)
        buckets = base + hash_off + 8
        chains = buckets + nbucket * 4
        put_u64(0x50, buckets)
        put_u64(0x58, chains)
        put_u64(0xA0, nchain)
        put_u64(0xA8, nbucket)

    image[obj_off + 0xC0] = 0x14
    image[obj_off + 0xC3] = flags
    return True


def link(source, output, *, allow_unresolved=False):
    modules = list(modules_at(source))
    if not modules or output.exists():
        raise ValueError("Expected input modules and a new output directory")
    exports = exported_symbols(modules)
    # Precompute circular doubly-linked rtld::ModuleObject addresses across modules with MOD0.
    obj_addrs = {}
    obj_order = []
    for module in modules:
        off = (module.info.get("mod0") or {}).get("module_object")
        if isinstance(off, int) and 0 <= off <= module.size - MODULE_OBJECT_SIZE:
            addr = module.base + off
            obj_addrs[module.name] = addr
            obj_order.append(module.name)
    # Place Horizon rtld's g_AutoLoadList / g_ManualLoadList sentinel nodes in rtld's
    # unused BSS tail so nn::ro::LookupSymbol and exlaunch's InitMemLayout both walk
    # an authentic circular list with a sentinel head.
    auto_sentinel_off = None
    auto_sentinel_addr = 0
    manual_sentinel_addr = 0
    rtld_mod = next((m for m in modules if m.name == "rtld"), None)
    if rtld_mod is not None and obj_order:
        rtld_mod0 = rtld_mod.info.get("mod0") or {}
        bss_end = max(int(rtld_mod0.get("bss_end") or 0),
                      int(rtld_mod0.get("module_object") or 0) + MODULE_OBJECT_SIZE)
        cand_off = (bss_end + 0xFF) & ~0xFF
        if cand_off + 0x200 <= rtld_mod.size:
            auto_sentinel_off = cand_off
            auto_sentinel_addr = rtld_mod.base + cand_off
            manual_sentinel_addr = rtld_mod.base + cand_off + 0x100
    # Build beside the destination and publish only after every import resolves.
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".pc-link-") as temporary:
        stage = Path(temporary) / "linked"
        stage.mkdir()
        manifest = []
        segments = []
        for module in modules:
            path = source / f"{module.name}.img"
            if path.stat().st_size != module.size:
                raise ValueError(f"{module.name}: incorrect flat image size")
            target = stage / path.name
            shutil.copyfile(path, target)
            with target.open("r+b") as file, mmap.mmap(file.fileno(), 0) as image:
                unresolved = relocate(module, image, exports, allow_unresolved=allow_unresolved)
                if module.name in obj_addrs:
                    idx = obj_order.index(module.name)
                    if auto_sentinel_addr:
                        prev_addr = auto_sentinel_addr if idx == 0 else obj_addrs[obj_order[idx - 1]]
                        next_addr = auto_sentinel_addr if idx == len(obj_order) - 1 else obj_addrs[obj_order[idx + 1]]
                    else:
                        prev_addr = obj_addrs[obj_order[(idx - 1) % len(obj_order)]]
                        next_addr = obj_addrs[obj_order[(idx + 1) % len(obj_order)]]
                    populate_module_object(module, image, prev_addr, next_addr)
                if module.name == "rtld" and auto_sentinel_off is not None:
                    image[auto_sentinel_off:auto_sentinel_off + 0x200] = bytes(0x200)
                    U64.pack_into(image, auto_sentinel_off + 0x00, obj_addrs[obj_order[0]] & MASK)
                    U64.pack_into(image, auto_sentinel_off + 0x08, obj_addrs[obj_order[-1]] & MASK)
                    U64.pack_into(image, auto_sentinel_off + 0x100 + 0x00, manual_sentinel_addr & MASK)
                    U64.pack_into(image, auto_sentinel_off + 0x100 + 0x08, manual_sentinel_addr & MASK)
                if auto_sentinel_addr:
                    for sym in module.info["symbols"]:
                        if not sym.get("defined"):
                            continue
                        sname = sym.get("name")
                        val = sym.get("value", -1)
                        if sname == "_ZN2nn2ro6detail15g_pAutoLoadListE" and 0 <= val <= len(image) - 8:
                            U64.pack_into(image, val, auto_sentinel_addr & MASK)
                        elif sname == "_ZN2nn2ro6detail17g_pManualLoadListE" and 0 <= val <= len(image) - 8:
                            U64.pack_into(image, val, manual_sentinel_addr & MASK)
            manifest.append(f"{module.name}\t{module.base:#x}\t{module.size:#x}\t{module.info['module_id']}\n")
            seg_row = module_segment_row(module)
            if seg_row:
                segments.append(seg_row)
            msg = (f"{module.name}: {len(module.info['relr']):,} RELR, "
                   f"{len(module.info['relocations']):,} other relocations")
            if unresolved:
                sample = ", ".join(sorted(unresolved)[:3])
                more = f" (+{len(unresolved) - 3} more)" if len(unresolved) > 3 else ""
                msg += f", {len(unresolved)} unresolved bound to 0 ({sample}{more})"
            print(msg)
        (stage / "modules.tsv").write_text("".join(manifest), encoding="ascii")
        if segments:
            (stage / "segments.tsv").write_text("".join(segments), encoding="ascii")
        symbols = function_symbols(modules)
        plan = startup_plan(modules, symbols)
        if plan:
            (stage / "startup.tsv").write_text(
                "".join(f"{step}\t{module}\t{offset:#x}\n" for step, module, offset in plan),
                encoding="ascii",
            )
            override_names = list(dict.fromkeys((*HOST_BOOT_OVERRIDES, *RUNTIME_FAST_OVERRIDES)))
            overrides = [(name, *symbols[name]) for name in override_names if name in symbols]
            (stage / "startup-overrides.tsv").write_text(
                "".join(f"{name}\t{module}\t{offset:#x}\n" for name, module, offset in overrides),
                encoding="ascii",
            )
            imports = [(name, *symbols[name]) for name in HOST_BOOT_IMPORTS if name in symbols]
            (stage / "startup-imports.tsv").write_text(
                "".join(f"{name}\t{module}\t{offset:#x}\n" for name, module, offset in imports),
                encoding="ascii",
            )
        stage.rename(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("images", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--allow-unresolved", action="store_true",
                        help="Bind unresolved GLOBAL imports to 0 (Horizon rtld semantics for code mods)")
    args = parser.parse_args()
    try:
        link(args.images, args.output, allow_unresolved=args.allow_unresolved)
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
