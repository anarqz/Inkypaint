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


def bind_symbol(module, symbol, exports):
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
    raise ValueError(f"{module.name}: unresolved import {symbol['name']!r}")


def relocate(module, image, exports):
    info = module.info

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
            value = bind_symbol(module, symbols[index], exports)
            if kind != "JUMP_SLOT":
                value += reloc["addend"]
        else:
            raise ValueError(f"{module.name}: unsupported AArch64 relocation {kind!r} at {offset:#x}")
        U64.pack_into(image, offset, value & MASK)


# nxnative initializes the SDK before running DT_INIT in module load order.
# See dm/host/main.c and run_module_inits in dm/host/loader.c.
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
    for module in modules:
        offset = module.info.get("dynamic", {}).get("INIT")
        if offset and module.name != "rtld":
            plan.append(("DT_INIT", module.name, offset))
    plan.append(("nnMain", *symbols["nnMain"]))
    return plan


def link(source, output):
    modules = list(modules_at(source))
    if not modules or output.exists():
        raise ValueError("Expected input modules and a new output directory")
    exports = exported_symbols(modules)
    # Build beside the destination and publish only after every import resolves.
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".pc-link-") as temporary:
        stage = Path(temporary) / "linked"
        stage.mkdir()
        manifest = []
        for module in modules:
            path = source / f"{module.name}.img"
            if path.stat().st_size != module.size:
                raise ValueError(f"{module.name}: incorrect flat image size")
            target = stage / path.name
            shutil.copyfile(path, target)
            with target.open("r+b") as file, mmap.mmap(file.fileno(), 0) as image:
                relocate(module, image, exports)
            manifest.append(f"{module.name}\t{module.base:#x}\t{module.size:#x}\t{module.info['module_id']}\n")
            print(f"{module.name}: {len(module.info['relr']):,} RELR, "
                  f"{len(module.info['relocations']):,} other relocations")
        (stage / "modules.tsv").write_text("".join(manifest), encoding="ascii")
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
    args = parser.parse_args()
    try:
        link(args.images, args.output)
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
