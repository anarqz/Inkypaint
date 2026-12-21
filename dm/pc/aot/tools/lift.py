# SPDX-License-Identifier: GPL-3.0-or-later
# Adapted from kart-recomp v0.2.1. See dm/pc/README.md for provenance.
"""Function lifter: turns a module's functions into C++ source files.

Usage: python lift.py <out dir> <module> <gen dir> [--only addr,addr,... | --only-file path] [--chunk N] [--asm] [--stats-only]

Writes <gen dir>/<module>_NNN.cpp (functions), <gen dir>/<module>_table.cpp (address -> function table)
and <gen dir>/<module>_stats.json (coverage and the most common unsupported encodings).
"""
import argparse
import array
import collections
from concurrent.futures import ProcessPoolExecutor
import json
import mmap
import os
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import a64  # noqa: E402
from bootstrap_overrides import HOST_BOOT_OVERRIDES  # noqa: E402

try:
    import capstone
    _cs = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
except ImportError:
    _cs = None


def disasm(word, pc):
    if not _cs:
        return ""
    for _, _, m, o in _cs.disasm_lite(struct.pack("<I", word), pc):
        return f"{m} {o}".strip()
    return f".word {word:#010x}"


class Module:
    def __init__(self, out: Path, name: str):
        self.info = json.loads((out / f"{name}.json").read_text())
        self._img_file = (out / f"{name}.img").open("rb")
        self.img = mmap.mmap(self._img_file.fileno(), 0, access=mmap.ACCESS_READ)
        self.base = 0  # lifted module-relative; generated code adds the runtime base MB
        self.funcs = json.loads((out / f"{name}.funcs.json").read_text())
        self.starts = {
            self.base + a
            for f in self.funcs
            for a in (f["addr"], *f.get("extra_entries", ()))
        }
        self.direct_starts = self.starts
        self.leaf_returns = set()
        text = next(s for s in self.info["segments"] if s["name"] == "text")
        self.text = (self.base + text["addr"], self.base + text["addr"] + text["size"])

    def close(self):
        if getattr(self, "img", None) is not None:
            self.img.close()
            self.img = None
        if getattr(self, "_img_file", None) is not None:
            self._img_file.close()
            self._img_file = None

    def word(self, addr):
        return struct.unpack_from("<I", self.img, addr - self.base)[0]

    def read(self, addr, size, signed):
        fmt = {1: "b", 2: "h", 4: "i", 8: "q"}[size]
        return struct.unpack_from("<" + (fmt if signed else fmt.upper()), self.img, addr - self.base)[0]


class WorkerModule:
    """Lightweight read-only view of a module for ProcessPoolExecutor workers (shares .img via mmap)."""
    def __init__(self, img_path: Path, text, starts, direct_starts, leaf_returns):
        self._img_file = img_path.open("rb")
        self.img = mmap.mmap(self._img_file.fileno(), 0, access=mmap.ACCESS_READ)
        self.base = 0
        self.text = text
        self.starts = starts
        self.direct_starts = direct_starts
        self.leaf_returns = leaf_returns

    def word(self, addr):
        return struct.unpack_from("<I", self.img, addr - self.base)[0]

    def read(self, addr, size, signed):
        fmt = {1: "b", 2: "h", 4: "i", 8: "q"}[size]
        return struct.unpack_from("<" + (fmt if signed else fmt.upper()), self.img, addr - self.base)[0]


# ---------------------------------------------------------------- jump tables

def find_def(insns, i, reg, window=24):
    """Index of the closest preceding instruction that defines `reg`, or None if unknown."""
    for j in range(i - 1, max(-1, i - 1 - window), -1):
        ins = insns[j][2]
        if ins is None:
            return None
        if ins.kind != "op":
            return None
        info = ins.info
        if info.get("rd") == reg or (info.get("op") in ("ldr", "ldr_reg") and info.get("rt") == reg and not info.get("v")):
            return j
        if reg in gp_writes(insns[j][1], ins)[0]:
            return None  # an instruction the analysis does not model writes this register
    return None


def const_value(mod, insns, i, reg, depth=0, window=24):
    """Resolve reg to a constant at instruction i through adr/adrp/add-imm/movz/movk chains."""
    if depth > 6:
        return None
    j = find_def(insns, i, reg, window)
    if j is None:
        return None
    info = insns[j][2].info
    op = info.get("op")
    if op in ("adr", "adrp", "movz"):
        return info["value"]
    if op == "add" and info.get("rn") != 31:
        b = const_value(mod, insns, j, info["rn"], depth + 1)
        return None if b is None else (b + info["imm"]) & ((1 << 64) - 1)
    if op == "movk":
        b = const_value(mod, insns, j, info["rd"], depth + 1)
        return None if b is None else (b & ~info["mask"]) | info["value"]
    if op == "mov":
        return const_value(mod, insns, j, info["rm"], depth + 1)
    return None


CALL_CLOBBERS = frozenset(range(19)) | {30}


def gp_writes(w, ins):
    """General-purpose registers an instruction may write (over-approximated) and whether the
    write is a load relative to sp (a spill reload or epilogue restore)."""
    regs, stack = set(), False
    if ins is None:
        return set(range(31)), False
    if ins.kind in ("call", "icall"):
        return set(CALL_CLOBBERS), False
    if ins.kind != "op":
        return regs, False
    a64b = a64.bits
    op0 = a64b(w, 28, 25)
    rt, rn = w & 0x1F, a64b(w, 9, 5)
    if op0 in (0b1000, 0b1001) or op0 & 0b0111 == 0b0101:
        regs.add(rt)
    elif op0 & 0b0101 == 0b0100:
        v = a64b(w, 26, 26)
        if a64b(w, 29, 24) == 0b001000:
            regs |= {rt, a64b(w, 14, 10), a64b(w, 20, 16)}
        elif a64b(w, 29, 27) == 0b011 and not a64b(w, 24, 24):
            if not v:
                regs.add(rt)
        elif a64b(w, 29, 27) == 0b101:
            if a64b(w, 22, 22) and not v:
                regs |= {rt, a64b(w, 14, 10)}
                stack = rn == 31
            if a64b(w, 25, 23) in (1, 3):
                regs.add(rn)
        elif a64b(w, 29, 27) == 0b111:
            load = a64b(w, 23, 22) != 0
            if load and not v:
                regs.add(rt)
                stack = rn == 31
            if not a64b(w, 24, 24) and not a64b(w, 21, 21) and a64b(w, 11, 10) in (1, 3):
                regs.add(rn)
            if not a64b(w, 24, 24) and a64b(w, 21, 21) and a64b(w, 11, 10) == 0:
                regs.add(rt)  # LSE atomics return the old value
        elif a64b(w, 23, 23):
            regs.add(rn)  # SIMD structure load/store with post-index
    elif op0 in (0b1010, 0b1011):
        if a64b(w, 31, 22) == 0b1101010100 and a64b(w, 21, 21):
            regs.add(rt)  # mrs
    else:  # FP / SIMD: only the forms that write a general register
        if a64b(w, 30, 29) == 0 and a64b(w, 28, 24) == 0b11110:
            if a64b(w, 21, 21) and a64b(w, 15, 10) == 0 and a64b(w, 18, 16) in (0, 1, 4, 5, 6):
                regs.add(rt)
            elif not a64b(w, 21, 21) and a64b(w, 20, 19) == 3:
                regs.add(rt)
        elif a64b(w, 31, 31) == 0 and a64b(w, 29, 21) == 0b001110000 and not a64b(w, 15, 15) \
                and a64b(w, 10, 10) and a64b(w, 14, 11) in (0b0101, 0b0111):
            regs.add(rt)
    regs.discard(31)
    return regs, stack


def build_preds(insns, start, tables=None):
    """Predecessor lists over instruction indices: direct branches, fallthrough, and the edges of
    jump tables already resolved exactly (`tables`: br pc -> target pcs)."""
    preds = [[] for _ in insns]
    end = start + 4 * len(insns)
    for i, (pc, w, ins) in enumerate(insns):
        kind = ins.kind if ins else "trap"
        if kind in ("b", "bcond") and start <= ins.target < end:
            preds[(ins.target - start) // 4].append(i)
        if kind not in ("b", "ret", "ijump", "trap") and i + 1 < len(insns):
            preds[i + 1].append(i)
        if tables and pc in tables:
            for t in set(tables[pc]):
                preds[(t - start) // 4].append(i)
    return preds


def reaching_const(mod, insns, preds, i, reg):
    """Value of `reg` just before instruction i if every definition reaching it is the same constant.

    Walks the control-flow graph backwards from i. Reaching the function entry, a call that
    clobbers reg, a load or any non-constant definition makes the value unknown.
    """
    values = set()
    seen = set()
    work = list(preds[i])
    while work:
        j = work.pop()
        if j in seen:
            continue
        seen.add(j)
        pc, w, ins = insns[j]
        regs, _ = gp_writes(w, ins)
        if reg in regs:
            v = const_value(mod, insns, j + 1, reg)
            if v is None:
                return None
            values.add(v)
            if len(values) > 1:
                return None
            continue
        if j == 0:
            return None  # reached the entry without a definition: reg is an argument
        # Instructions without known predecessors are only reachable through jump tables
        # (often the one being resolved). Ignoring them is safe: the emitted switch compares the
        # runtime target against its labels, so a wrong guess traps instead of misdirecting.
        work.extend(preds[j])
    return values.pop() if len(values) == 1 else None


def table_bound(mod, insns, i, idx_reg):
    """Find a bound guarding the jump-table index (following register copies).

    Returns `(count, bitmask)`:
      - `cmp idx, #N` -> `(N + 1, None)`
      - `and idx, src, #mask` / `and idx, src, reg_const` / `ubfx` -> `(mask + 1, mask)`
      - unknown -> `(None, None)`
    """
    aliases = {idx_reg}
    for j in range(i - 1, max(-1, i - 40), -1):
        ins = insns[j][2]
        if ins is None:
            continue
        info = ins.info
        if info.get("op") == "subs" and info.get("rd") == 31 and info.get("rn") in aliases:
            return info["imm"] + 1, None
        written = gp_writes(insns[j][1], ins)[0] & aliases
        if not written:
            continue
        # Earlier values of an overwritten register are unrelated to the index, unless the
        # write is a copy whose source carries the same value.
        aliases -= written
        op = info.get("op")
        if op == "mov":
            aliases.add(info["rm"])
        elif op == "and_imm":
            if info["imm"] == 0xFFFFFFFF:
                aliases.add(info["rn"])  # zero-extension: the 32-bit compare bounds it the same way
            elif 0 < info["imm"] <= 4095:
                return info["imm"] + 1, info["imm"]
        elif op == "ubfx":
            if 0 < info["mask"] <= 4095:
                return info["mask"] + 1, info["mask"]
        elif op == "and_reg":
            m = const_value(mod, insns, j, info["rm"])
            if m is None:
                m = const_value(mod, insns, j, info["rn"])
            if m is not None and 0 < m <= 4095:
                return m + 1, m
        if not aliases:
            return None, None
    return None, None


def resolve_jump_table(mod, insns, i, reg, start, end, tables=None):
    """Return (targets, exact) for a switch-table `br`, or None if it does not look like one.

    When the table cannot be read exactly, falls back to a conservative superset: every
    instruction the table could reach given the entry width and the base address.
    """
    # Compilers can hoist many unrelated constant loads between the add and the br.
    j = find_def(insns, i, reg, window=64)
    if j is None:
        return None
    add = insns[j][2].info
    if add.get("op") not in ("addsub_ext", "addsub_reg") or add.get("sub") or add.get("s"):
        return None
    k = find_def(insns, j, add["rm"])
    if k is None:
        return None
    ld = insns[k][2].info
    if ld.get("op") != "ldr_reg" or ld.get("v"):
        return None
    shift = add["amt"]
    size = 1 << ld["size"]
    signed = ld["signed"] or add.get("option") in (4, 5, 6)
    preds = None
    base = const_value(mod, insns, j, add["rn"])
    if base is None:
        preds = build_preds(insns, start, tables)
        base = reaching_const(mod, insns, preds, j, add["rn"])
    table = const_value(mod, insns, k, ld["rn"], window=200)
    if table is None:
        preds = preds or build_preds(insns, start, tables)
        table = reaching_const(mod, insns, preds, k, ld["rn"])
    count, bitmask = table_bound(mod, insns, k, ld["rm"])

    if base is not None and table is not None:
        if bitmask is not None:
            # Sparse bitmasked switch tables (e.g. `and w9, w10, #0x13`) only index values where
            # `(e & ~bitmask) == 0`; LLVM fills unreachable holes with an out-of-function sentinel.
            targets = []
            ok = True
            for e in range(bitmask + 1):
                if e & ~bitmask:
                    continue
                try:
                    t = (base + (mod.read(table + e * size, size, signed) << shift)) & ((1 << 64) - 1)
                except struct.error:
                    ok = False
                    break
                if not (start <= t < end) or t & 3:
                    ok = False
                    break
                targets.append(t)
            if ok and targets:
                return targets, True
        elif count is not None and count <= 4096:
            targets = []
            for e in range(count):
                try:
                    t = (base + (mod.read(table + e * size, size, signed) << shift)) & ((1 << 64) - 1)
                except struct.error:
                    break
                if not (start <= t < end) or t & 3:
                    break
                targets.append(t)
            else:
                return targets, True

    lo, hi = start, end
    if base is not None and size == 1:
        lo_e, hi_e = (-128, 127) if signed else (0, 255)
        lo, hi = max(start, base + (lo_e << shift)), min(end, base + (hi_e << shift) + 4)
    return list(range(lo, hi, 4)), False


# ---------------------------------------------------------------- emitting

def write_if_changed(path, text):
    """Keep unchanged files untouched so the build only recompiles chunks that changed."""
    if path.exists() and path.read_text() == text:
        return
    path.write_text(text)


# Loop back-edges check the preemption flag so a guest thread that spins can be descheduled.
POLL = "if (c->halt.load(std::memory_order_relaxed)) guest_yield(c); "


# Generated function names carry the module so several modules link into one binary.
PREFIX = "f"


def fname(addr):
    return f"{PREFIX}_{addr:x}"


def lift_function(mod, start, size, with_asm, stats, entries=None):
    """Lift [start, start+size) as one C++ function. With `entries` (a multi-entry region), the
    body takes the entry address and dispatches to it, and each entry gets a wrapper."""
    end = start + size
    insns = []
    unsupported = []
    labels = set(entries or ())
    callees = set()
    ijumps = []
    for pc in range(start, end, 4):
        w = mod.word(pc)
        try:
            ins = a64.decode(w, pc)
        except a64.Unsupported as e:
            ins = None
            unsupported.append(str(e))
        insns.append((pc, w, ins))

        if ins is None:
            continue
        if ins.kind in ("b", "bcond") and start <= ins.target < end:
            labels.add(ins.target)
        elif ins.kind in ("b", "bcond", "call"):
            callees.add(ins.target)
        elif ins.kind == "ijump" and ins.info.get("rn") is not None:
            ijumps.append(len(insns) - 1)

    # Resolve switch tables to a fixpoint: an exactly resolved table adds CFG edges that can
    # make the table register of a nested switch (reached only through those edges) resolvable.
    exact_tables, jt = {}, {}
    pending = ijumps
    while pending:
        progress, still = False, []
        for i in pending:
            pc = insns[i][0]
            res = resolve_jump_table(mod, insns, i, insns[i][2].info["rn"], start, end, exact_tables)
            if res and res[1]:
                exact_tables[pc] = jt[pc] = res[0]
                progress = True
            else:
                still.append(i)
                if res:
                    jt[pc] = res[0]
                else:
                    jt.pop(pc, None)
        pending = still if progress else []
    for i in ijumps:
        pc = insns[i][0]
        if pc in exact_tables:
            stats["jump_tables"] += 1
        elif pc in jt:
            stats["jump_tables_superset"] += 1
        else:
            stats["indirect_tail_calls"] += 1
    for targets in jt.values():
        labels.update(targets)

    # One unit per instruction: its label, its line and the instructions it may continue at (for --regcache)
    units = []
    for i, (pc, w, ins) in enumerate(insns):
        unit = {"label": f"L_{pc:x}:" if pc in labels else None, "text": None, "succ": []}
        units.append(unit)
        comment = f"  // {pc:x}: {disasm(w, pc)}" if with_asm else ""
        if ins is None:
            unit["text"] = f"    guest_trap(c, {a64.guest_addr(pc)}, 0xFFFF);  // unsupported{comment}"
            continue
        k = ins.kind
        lines = list(ins.code)
        if k == "b":
            if start <= ins.target < end:
                lines.append(f"{POLL if ins.target <= pc else ''}goto L_{ins.target:x};")
            else:
                lines.append(tail_call(mod, ins.target, pc, callees))
        elif k == "bcond":
            if start <= ins.target < end and ins.target <= pc:
                lines.append(f"if ({ins.cond}) {{ {POLL}goto L_{ins.target:x}; }}")
            elif start <= ins.target < end:
                lines.append(f"if ({ins.cond}) goto L_{ins.target:x};")
            else:
                lines.append(f"if ({ins.cond}) {{ {tail_call(mod, ins.target, pc, callees)} }}")
        elif k == "call":
            if ins.target in mod.direct_starts:
                lines.append(f"{fname(ins.target)}(c);")
            elif ins.target not in mod.leaf_returns:
                lines.append(f"call_indirect(c, {a64.guest_addr(ins.target)});")
        elif k == "icall":
            # Braced so the temporary does not sit between a goto and its label.
            lines = ["{"] + lines + [f"call_indirect(c, {ins.reg});", "}"]
        elif k == "ijump":
            if pc in jt:
                cases = " ".join(f"case {t:#x}ull: goto L_{t:x};" for t in sorted(set(jt[pc])))
                lines.append(f"{POLL}switch ({ins.reg} - MB) {{ {cases} default: guest_unresolved_jump(c, {a64.guest_addr(pc)}, {ins.reg}); }}")
            else:
                lines.append(f"call_indirect(c, {ins.reg}); return;")
        elif k == "ret":
            lines.append("return;")
        unit["text"] = "    " + " ".join(lines) + comment if lines else f"   {comment}" if comment else None
        if not REGCACHE:
            continue
        internal = start <= getattr(ins, "target", -1) < end
        if k == "b":
            unit["succ"] = [(ins.target - start) // 4] if internal else []
        elif k == "bcond":
            unit["succ"] = ([(ins.target - start) // 4] if internal else []) + [i + 1]
        elif k == "ijump":
            unit["succ"] = sorted({(t - start) // 4 for t in jt[pc]}) if pc in jt else []
        elif k not in ("ret", "trap"):
            unit["succ"] = [i + 1]

    last = insns[-1][2] if insns else None
    if last is None or last.kind not in ("b", "ret", "trap", "ijump"):
        if end in mod.starts:
            call = tail_call(mod, end, end, callees)
            units.append({"label": None, "text": f"    {call}  // falls through into the next function", "succ": []})
        else:
            units.append({"label": None, "text": f"    guest_trap(c, {a64.guest_addr(end)}, 0xFFFE);  // fell off the end", "succ": []})
    decls = []
    if REGCACHE:
        if units and len(units) in units[-1]["succ"]:
            units[-1]["succ"].remove(len(units))
        decls = regcache(units, [(e - start) // 4 for e in entries] if entries else [0])
    body = []
    for u in units:
        if u["label"]:
            body.append(u["label"])
        if u["text"] is not None:
            body.append(u["text"])
    head = "".join(d + "\n" for d in decls)

    if unsupported:
        stats["functions_with_unsupported"] += 1
        for u in set(unsupported):
            stats["blocked_by"][u] += 1
        for u in unsupported:
            stats["unsupported_insns"][u] += 1
    stats["functions"] += 1
    stats["instructions"] += len(insns)
    if entries:
        rname = f"{PREFIX}_r_{start:x}"
        cases = " ".join(f"case {e:#x}ull: goto L_{e:x};" for e in entries)
        code = (f"void {rname}(Ctx* c, uint64_t entry) {{\n" + head + f"    switch (entry) {{ {cases} }}\n" + "\n".join(body) + "\n}\n"
                + "".join(f"void {fname(e)}(Ctx* c) {{ {rname}(c, {e:#x}ull); }}\n" for e in entries))
    else:
        code = f"void {fname(start)}(Ctx* c) {{\n" + head + "\n".join(body) + "\n}\n"
    if any(len(t) > 256 for pc, t in jt.items() if pc not in exact_tables):
        # Thousands of possible goto targets make MSVC's optimizer run for hours; these few
        # functions are compiled unoptimised instead.
        code = '#pragma optimize("", off)\n' + code + '#pragma optimize("", on)\n'
    return code, callees, not unsupported


# ------------------------------------------------------------------ register caching (--regcache)
# The guest registers, sp and the flags a function uses live in C++ locals instead of the Ctx: every c->x[n] was a
# memory access, and as stores through guest pointers might alias the Ctx to the compiler, none stayed in a host
# register. The locals go back to the Ctx before anything that may read or change it (calls, system calls, traps,
# returns) and are read again after it. g_membase and the module base are read once per function too.

REG_RE = re.compile(r"c->x\[(\d+)\]")
FLAG_RE = re.compile(r"c->(n|z|cf|vf)\b")
FLAG_HELPERS_RE = re.compile(r"\b(adds64|adds32|logic_flags64|logic_flags32|fcmp_flags|set_nzcv|get_nzcv)(<[^<>()]*>)?\(c([,)])")
CALL_RE = re.compile(r"\b([A-Za-z_][A-Za-z_0-9]*)(<[^<>()]*>)?\(c([,)])")
KEEP_C = {"excl_store", "excl_load_pair", "excl_store_pair", "guest_yield"}   # read only the monitor / nothing of the registers
NORETURN = {"guest_trap", "guest_unresolved_jump"}
WRITE_RE = re.compile(r"\bX_(\d+)\s*(?:[-+*/%&|^]|<<|>>)?=(?!=)")
RETURN_RE = re.compile(r"\breturn;")
# LIFT_VREGCACHE=1: the NEON registers too (V_<n>, V128 locals). Stores through guest pointers may alias the Ctx to
# the compiler, so every c->v[n] was reloaded after each guest store; ~half the hot functions' instructions were moves.
# Vector helpers take V128 values, never c; the one that writes through a reference is setl.
VREGCACHE = os.environ.get("LIFT_VREGCACHE", "0") == "1"
VREG_RE = re.compile(r"c->v\[(\d+)\]")
VWRITE_RE = re.compile(r"\bV_(\d+)(?:\.(?:lo|hi|b|h|w|f|d)(?:\[[^\]]*\])?)?\s*(?:[-+*/%&|^]|<<|>>)?=(?!=)")
VSETL_RE = re.compile(r"\bsetl<[^<>()]*>\(V_(\d+),")
VBIT0 = 40   # V register n's bit in the dirty sets: 1 << (VBIT0 + n)
_LDST_RE = re.compile(r"\b(ld|st)<([^<>()]*)>\(")
_TAIL_RET_RE = re.compile(r"\s*return;")
_SP_WRITE_RE = re.compile(r"\bSP_\s*(?:[-+*/%&|^]|<<|>>)?=(?!=)")
_FLAG_FIELD_WRITE_RE = re.compile(r"\bF\.(n|z|cf|vf)\s*=(?!=)")
_FLAG_WHOLE_WRITE_RE = re.compile(r"\bF\s*=(?!=)")
_XREG_USED_RE = re.compile(r"\bX_(\d+)\b")
_VREG_USED_RE = re.compile(r"\bV_(\d+)\b")
_MB_RE = re.compile(r"\bMB\b")


def rewrite_line(text):
    """A line with registers, sp and flags as locals and its escapes wrapped: \\x01W<n>\\x01 (write back) and \\x01R
    (read again) placeholders, filled in by regcache. -> (text, escapes, ends): whether it has escapes that
    continue, and whether every way through it leaves the function."""
    if "c->" in text or "(c" in text:
        if "(" in text:
            text = FLAG_HELPERS_RE.sub(lambda m: f"{m.group(1)}{m.group(2) or ''}(&F{m.group(3)}", text)
        if "c->" in text:
            text = REG_RE.sub(r"X_\1", text)
            if VREGCACHE:
                text = VREG_RE.sub(r"V_\1", text)
            if "c->sp" in text:
                text = text.replace("c->sp", "SP_")
            if "c->" in text:
                text = FLAG_RE.sub(r"F.\1", text)
    if "<" in text and ("ld<" in text or "st<" in text):
        text = _LDST_RE.sub(lambda m: f"{m.group(1)}m<{m.group(2)}>(M_, ", text)
    if "(c" not in text and "return" not in text:
        return text, False
    res, i, resumes = [], 0, False
    while True:
        m = CALL_RE.search(text, i)
        r = RETURN_RE.search(text, i)
        if r and (not m or r.start() < m.start()):
            res.append(text[i:r.start()])
            res.append("{ \x01W return; }")
            i = r.end()
            continue
        if not m:
            res.append(text[i:])
            break
        name = m.group(1)
        if name in KEEP_C:
            res.append(text[i:m.end()])
            i = m.end()
            continue
        # the statement: to the closing parenthesis of this call and its ';'
        before = text[:m.start()].rstrip()
        assert not before or before[-1] in ";{}):", (name, text[max(0, m.start() - 60):m.end() + 20])
        j = m.end()
        if m.group(3) == ",":
            depth = 1
            while depth:
                ch = text[j]
                depth += ch == "("
                depth -= ch == ")"
                j += 1
        assert text[j] == ";", (name, text[m.start():j + 10])
        stmt = text[m.start():j + 1]
        res.append(text[i:m.start()])
        k = j + 1
        tail = _TAIL_RET_RE.match(text, k)
        if tail:
            res.append("{ \x01W " + stmt + " return; }")
            k = tail.end()
        elif name in NORETURN:
            res.append("{ \x01W " + stmt + " }")
        else:
            res.append("{ \x01W " + stmt + " \x01R }")
            resumes = True
        i = k
    return "".join(res), resumes


SP_BIT, FLAGS_BIT = 1 << 32, 1 << 33


def written_bits(text):
    bits = 0
    if "X_" in text:
        for n in WRITE_RE.findall(text):
            bits |= 1 << int(n)
    if VREGCACHE and "V_" in text:
        for n in VWRITE_RE.findall(text):
            bits |= 1 << (VBIT0 + int(n))
        for n in VSETL_RE.findall(text):
            bits |= 1 << (VBIT0 + int(n))
    if "SP_" in text and _SP_WRITE_RE.search(text):
        bits |= SP_BIT
    if "F" in text and ("&F" in text or _FLAG_FIELD_WRITE_RE.search(text) or _FLAG_WHOLE_WRITE_RE.search(text)):
        bits |= FLAGS_BIT
    return bits


def regcache(units, entries):
    """Rewrites the units' lines to keep registers in locals; -> the function's declarations. A write-back stores
    the locals that may differ from the Ctx there: written since the entry or the last escape on some way to it."""
    for u in units:
        if u["text"] is None:
            u["w"], u["resumes"] = 0, False
            continue
        u["text"], u["resumes"] = rewrite_line(u["text"])
        u["w"] = written_bits(u["text"].replace("\x01R", "") if "\x01R" in u["text"] else u["text"])
    # forward dataflow: registers that may differ from the Ctx on entry to each unit
    dirty = [None] * len(units)
    work = []
    for e in entries:
        dirty[e] = 0
        work.append(e)
    while work:
        i = work.pop()
        u = units[i]
        out = 0 if u["resumes"] else dirty[i] | u["w"]
        for j in u["succ"]:
            if dirty[j] is None or (dirty[j] | out) != dirty[j]:
                dirty[j] = out if dirty[j] is None else dirty[j] | out
                work.append(j)
    text_all = "\n".join(u["text"] for u in units if u["text"])
    regs = sorted({int(n) for n in _XREG_USED_RE.findall(text_all)}) if "X_" in text_all else []
    sp_used = "SP_" in text_all
    flags_used = "F." in text_all or "&F" in text_all or "F = " in text_all
    vregs = sorted({int(n) for n in _VREG_USED_RE.findall(text_all)}) if VREGCACHE and "V_" in text_all else []
    rl = [f"X_{n} = c->x[{n}];" for n in regs] + [f"V_{n} = c->v[{n}];" for n in vregs]
    if sp_used:
        rl.append("SP_ = c->sp;")
    if flags_used:
        rl.append("F = Flags{c->n, c->z, c->cf, c->vf};")
    reload = " ".join(rl)

    def write_back(bits):
        wb = [f"c->x[{n}] = X_{n};" for n in range(32) if bits >> n & 1]
        if VREGCACHE:
            wb += [f"c->v[{n}] = V_{n};" for n in range(32) if bits >> (VBIT0 + n) & 1]
        if bits & SP_BIT:
            wb.append("c->sp = SP_;")
        if bits & FLAGS_BIT:
            wb.append("c->n = F.n; c->z = F.z; c->cf = F.cf; c->vf = F.vf;")
        return " ".join(wb)

    uses_mb = False
    for i, u in enumerate(units):
        t = u["text"]
        if t is None:
            continue
        # (unreachable units: everything their line writes)
        if "\x01W" in t:
            t = t.replace("\x01W", write_back((dirty[i] or 0) | u["w"]))
        if "\x01R" in t:
            t = t.replace("\x01R", reload)
        if "MB" in t and _MB_RE.search(t):
            uses_mb = True
            t = _MB_RE.sub("MB_", t)
        u["text"] = t
    decls = []
    if "M_" in text_all:
        decls.append("const uintptr_t M_ = g_membase;")
    if uses_mb:
        decls.append("const uint64_t MB_ = MB;")
    if regs:
        decls.append("uint64_t " + ", ".join(f"X_{n} = c->x[{n}]" for n in regs) + ";")
    if vregs:
        decls.append("V128 " + ", ".join(f"V_{n} = c->v[{n}]" for n in vregs) + ";")
    if sp_used:
        decls.append("uint64_t SP_ = c->sp;")
    if flags_used:
        decls.append("Flags F{c->n, c->z, c->cf, c->vf};")
    return ["    " + " ".join(decls)] if decls else []


# LIFT_REGCACHE=0: registers stay in the Ctx (the code as before)
REGCACHE = os.environ.get("LIFT_REGCACHE", "1") != "0"


def tail_call(mod, target, pc, callees):
    if target in mod.leaf_returns:
        return "return;"
    if target in mod.direct_starts:
        callees.add(target)
        return f"{fname(target)}(c); return;"
    return f"call_indirect(c, {a64.guest_addr(target)}); return;"


_WORKER_MOD = None
_WORKER_ASM = False


def _pack_u64_set(values):
    return array.array("Q", values).tobytes()


def _unpack_u64_set(raw):
    arr = array.array("Q")
    arr.frombytes(raw)
    return set(arr)


def _worker_init(img_path_str, module_name, text_range, starts_raw, direct_raw, leaf_raw, asm_flag):
    global _WORKER_MOD, _WORKER_ASM, PREFIX
    PREFIX = module_name
    _WORKER_ASM = asm_flag
    _WORKER_MOD = WorkerModule(
        Path(img_path_str),
        text_range,
        _unpack_u64_set(starts_raw),
        _unpack_u64_set(direct_raw),
        _unpack_u64_set(leaf_raw),
    )


def _lift_batch(batch):
    mod = _WORKER_MOD
    asm_flag = _WORKER_ASM
    direct_starts = mod.direct_starts
    local_stats = {
        "functions": 0,
        "instructions": 0,
        "functions_with_unsupported": 0,
        "jump_tables": 0,
        "jump_tables_superset": 0,
        "indirect_tail_calls": 0,
        "blocked_by": collections.Counter(),
        "unsupported_insns": collections.Counter(),
    }
    results = []
    for start, size, entries, clean_addrs, is_hot in batch:
        code, callees, ok = lift_function(mod, start, size, asm_flag, local_stats, entries)
        direct_callees = tuple(t for t in callees if t in direct_starts)
        defs = tuple(entries) if entries else (start,)
        results.append((code, direct_callees, ok, defs, clean_addrs, is_hot))
    return results, local_stats


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("module")
    ap.add_argument("gen")
    subset = ap.add_mutually_exclusive_group()
    subset.add_argument("--only", help="comma-separated module-relative function offsets")
    subset.add_argument("--only-file", type=Path, help="file of hexadecimal module-relative offsets, one per line")
    ap.add_argument("--include-leaf-returns", action="store_true",
                    help="Include every discovered single-instruction RET entry in a subset build")
    ap.add_argument("--chunk", type=int, default=600)
    ap.add_argument("--jobs", "-j", type=int, default=1, help="parallel worker processes for function lifting")
    ap.add_argument("--asm", action="store_true", help="annotate each line with its disassembly")
    ap.add_argument("--stats-only", action="store_true")
    ap.add_argument("--hot", help="file of function names (<module>_<hex>, one a line): lifted into <module>_hot_*.cpp, "
                                  "a few a file, which build_lib.py compiles with MSVC's huge-function optimization")
    ap.add_argument("--hot-chunk", type=int, default=6)
    a = ap.parse_args()

    mod = Module(Path(a.out), a.module)
    global PREFIX
    PREFIX = f"{a.module}"
    gen = Path(a.gen)
    gen.mkdir(parents=True, exist_ok=True)
    funcs = mod.funcs
    if a.only is not None or a.only_file is not None:
        try:
            offsets = a.only_file.read_text(encoding="ascii").split() if a.only_file else a.only.split(",")
            wanted = {int(offset, 16) for offset in offsets}
        except (OSError, ValueError) as error:
            ap.error(f"invalid AOT function selection: {error}")
        if not wanted:
            ap.error("empty AOT function selection")
        regions = {f["region"] for f in funcs if f["addr"] in wanted and "region" in f}
        funcs = [f for f in funcs if f["addr"] in wanted or f.get("region") in regions]
        selected = {f["addr"] for f in funcs}
        if not wanted <= selected:
            ap.error("unknown function entries: " + ", ".join(hex(a) for a in sorted(wanted - selected)))
        mod.direct_starts = {mod.base + addr for addr in selected}

    overrides = {
        mod.base + symbol["value"] for symbol in mod.info.get("symbols", [])
        if symbol["defined"] and symbol["name"] in HOST_BOOT_OVERRIDES
    }
    # Force indirect dispatch for runtime-hookable Splatoon 3 camera & UI functions
    # (build-ID + 4-word prologue verified so unrelated builds stay untouched).
    mod_id = (mod.info.get("module_id") or "").lower()
    if a.module == "main":
        hook_sites = []
        if mod_id.startswith("90550d9101b015325e1a1c2d4195adb4"):  # Splatoon 3 12.0.1
            hook_sites = [
                (0x28f5520, (0xd104c3ff, 0x6d093bef, 0x6d0a33ed, 0x6d0b2beb)),  # PlayerCamera update
                (0x28faf64, (0xd101c3ff, 0xa9047bfd, 0xa90557f6, 0xa9064ff4)),  # PlayerCamera compose
                (0x0aa5b90, (0x39416008, 0x52801029, 0x6a28013f, 0x540005c1)),  # nn::ui2d::Pane::Draw
            ]
        elif mod_id.startswith("28c4287aee36f7499da60f3e68b54c70"):  # Splatoon 3 11.3.0
            hook_sites = [
                (0x28f4e20, (0xd104c3ff, 0x6d093bef, 0x6d0a33ed, 0x6d0b2beb)),
                (0x28fa864, (0xd101c3ff, 0xa9047bfd, 0xa90557f6, 0xa9064ff4)),
                (0x0aa5880, (0x39416008, 0x52801029, 0x6a28013f, 0x540005c1)),
            ]
        elif mod_id.startswith("6cbb16698653e1af3c3a7602164819bb"):  # Splatoon 3 12.0.0
            hook_sites = [
                (0x28f54e0, (0xd104c3ff, 0x6d093bef, 0x6d0a33ed, 0x6d0b2beb)),
                (0x28faf24, (0xd101c3ff, 0xa9047bfd, 0xa90557f6, 0xa9064ff4)),
                (0x0aa5b90, (0x39416008, 0x52801029, 0x6a28013f, 0x540005c1)),
            ]
        for off, pro in hook_sites:
            addr = mod.base + off
            if addr in mod.direct_starts and all(mod.word(addr + 4 * k) == pro[k] for k in range(4)):
                overrides.add(addr)
    # A call still writes LR before arriving at RET x30. A direct call can
    # omit the host call, while the indirect table uses one shared function.
    return_candidates = mod.funcs if a.include_leaf_returns else funcs
    mod.leaf_returns = {
        mod.base + f["addr"] for f in return_candidates
        if f["size"] == 4 and "region" not in f
        and mod.base + f["addr"] not in overrides
        and mod.word(mod.base + f["addr"]) == 0xd65f03c0
    }
    mod.direct_starts = mod.direct_starts - overrides - mod.leaf_returns
    funcs = [f for f in funcs if mod.base + f["addr"] not in mod.leaf_returns]

    stats = {"functions": len(mod.leaf_returns), "instructions": len(mod.leaf_returns), "functions_with_unsupported": 0, "jump_tables": 0,
             "jump_tables_superset": 0, "indirect_tail_calls": 0, "blocked_by": collections.Counter(), "unsupported_insns": collections.Counter()}
    clean = [addr - mod.base for addr in sorted(mod.leaf_returns)]
    hot = set()
    if a.hot:
        for name in Path(a.hot).read_text().split():
            if name.startswith(a.module + "_"):
                hot.add(int(name[len(a.module) + 1:], 16))

    # A chunk of functions to a file; hot functions still count toward the chunk they would be in (so the other
    # files stay the same) but go to the hot files.
    written = set()

    class Chunk:
        def __init__(self, name, size, max_bytes=4 * 1024 * 1024):
            self.name, self.size, self.max_bytes, self.n = name, size, max_bytes, 0
            self.code, self.callees, self.defs, self.count, self.bytes = [], set(), set(), 0, 0

        def flush(self):
            if self.code and not a.stats_only:
                decls = "".join(f"void {fname(t)}(Ctx* c);\n" for t in sorted(self.callees | self.defs))
                body = "\n".join(self.code)
                extra_inc = '#include "crypto_simd.h"\n' if any(
                    tok in body for tok in ("vaese(", "vaesd(", "vaesmc(", "vaesimc(", "vpmull64(", "vsha1", "vsha256")
                ) else ""
                crc_head = (
                    '#if defined(__clang__) && (defined(__x86_64__) || defined(_M_X64))\n'
                    '#pragma clang attribute push (__attribute__((target("crc32"))), apply_to = function)\n'
                    '#endif\n'
                ) if "crc32c_" in body else ""
                crc_tail = (
                    '\n#if defined(__clang__) && (defined(__x86_64__) || defined(_M_X64))\n'
                    '#pragma clang attribute pop\n'
                    '#endif\n'
                ) if crc_head else ""
                path = gen / f"{a.module}_{self.name}{self.n:03}.cpp"
                write_if_changed(path, f'#include "cpu.h"\n{extra_inc}\n{crc_head}extern uint64_t g_base_{a.module};\n'
                                 f'#define MB g_base_{a.module}\n\n{decls}\n' + body + crc_tail)
                written.add(path)
            if self.count:
                self.n += 1
            self.code, self.callees, self.defs, self.count, self.bytes = [], set(), set(), 0, 0

    normal = Chunk("", a.chunk)
    hotc = Chunk("hot_", a.hot_chunk)
    # Huge unrolled functions (>256 KB of lifted C++) can stall Clang's optimizer for 30+ minutes;
    # route them into *_o0_*.cpp chunks compiled at -O0 without RT_FORCE_INLINE.
    o0c = Chunk("o0_", max(1, a.chunk // 4), max_bytes=8 * 1024 * 1024)
    HUGE_FN_BYTES = 256 * 1024

    region_members = {}
    for f in funcs:
        if "region" in f:
            region_members.setdefault(f["region"], []).append(f)

    work_items = []
    for f in funcs:
        start = mod.base + f["addr"]
        is_hot = f["addr"] in hot
        if "region" in f:
            if f["region"] != f["addr"]:
                continue  # lifted together with the region's first entry
            members = region_members[f["region"]]
            is_hot = bool(hot) and any(m["addr"] in hot for m in members)
            entries = sorted({mod.base + addr for m in members for addr in (m["addr"], *m.get("extra_entries", ()))})
            clean_addrs = tuple(m["addr"] for m in members)
            work_items.append((start, sum(m["size"] for m in members), entries, clean_addrs, is_hot))
        elif f.get("extra_entries"):
            entries = sorted({start, *(mod.base + e for e in f["extra_entries"])})
            work_items.append((start, f["size"], entries, (f["addr"],), is_hot))
        else:
            work_items.append((start, f["size"], None, (f["addr"],), is_hot))

    def emit_item(code, direct_callees, ok, defs, clean_addrs, is_hot):
        if ok:
            clean.extend(clean_addrs)
        is_huge = len(code) >= HUGE_FN_BYTES and not is_hot
        target = hotc if is_hot else (o0c if is_huge else normal)
        target.count += 1
        target.bytes += len(code)
        target.code.append(code)
        target.defs.update(defs)
        target.callees.update(direct_callees)
        if target.count >= target.size or target.bytes >= target.max_bytes:
            target.flush()

    total_items = len(work_items)
    workers = max(1, min(a.jobs, os.cpu_count() or 1))
    if workers > 1 and total_items >= 2000:
        batch_size = max(250, min(1000, total_items // (workers * 8)))
        batches = [work_items[i:i + batch_size] for i in range(0, total_items, batch_size)]
        initargs = (
            str(Path(a.out) / f"{a.module}.img"),
            a.module,
            mod.text,
            _pack_u64_set(mod.starts),
            _pack_u64_set(mod.direct_starts),
            _pack_u64_set(mod.leaf_returns),
            bool(a.asm),
        )
        done_items = 0
        next_report = 20000
        with ProcessPoolExecutor(max_workers=workers, initializer=_worker_init, initargs=initargs) as pool:
            # Emit in address order and release each batch's generated C++ immediately.
            # Retaining completed futures until the last batch kept an entire module in RAM.
            remaining = iter(batches)
            pending = collections.deque()
            for _ in range(min(len(batches), 2 * workers)):
                pending.append(pool.submit(_lift_batch, next(remaining)))
            while pending:
                batch_res, local_stats = pending.popleft().result()
                batch = next(remaining, None)
                if batch is not None:
                    pending.append(pool.submit(_lift_batch, batch))
                for k in ("functions", "instructions", "functions_with_unsupported",
                          "jump_tables", "jump_tables_superset", "indirect_tail_calls"):
                    stats[k] += local_stats[k]
                stats["blocked_by"].update(local_stats["blocked_by"])
                stats["unsupported_insns"].update(local_stats["unsupported_insns"])
                for item in batch_res:
                    emit_item(*item)
                done_items += len(batch_res)
                while done_items >= next_report and next_report < total_items:
                    print(f"  {done_items:,}/{total_items:,}", flush=True)
                    next_report += 20000
    else:
        direct_starts = mod.direct_starts
        for idx, (start, size, entries, clean_addrs, is_hot) in enumerate(work_items):
            code, callees, ok = lift_function(mod, start, size, a.asm, stats, entries)
            defs = tuple(entries) if entries else (start,)
            emit_item(code, (t for t in callees if t in direct_starts), ok, defs, clean_addrs, is_hot)
            if idx % 20000 == 0 and idx:
                print(f"  {idx:,}/{total_items:,}", flush=True)
    normal.flush()
    hotc.flush()
    o0c.flush()
    mod.close()
    if not a.stats_only:
        for old in gen.glob(f"{a.module}_*.cpp"):
            suffix = old.stem[len(a.module) + 1:]
            if old not in written and re.fullmatch(r"(?:hot_|o0_)?[0-9]{3,}", suffix):
                old.unlink()

    if not a.stats_only:
        lifted = sorted(
            mod.leaf_returns
            | {mod.base + a for f in funcs for a in (f["addr"], *f.get("extra_entries", ()))}
        )
        decls = "".join(f"void {fname(t)}(Ctx* c);\n" for t in lifted if t not in mod.leaf_returns)
        if mod.leaf_returns:
            decls += "static void leaf_return(Ctx*) {}\n"
        rows = ",\n".join(f"    {{{t:#x}ull, {'leaf_return' if t in mod.leaf_returns else fname(t)}}}"
                           for t in lifted)
        write_if_changed(gen / f"{a.module}_table.cpp", 
            f'#include "cpu.h"\n#include "table.h"\n\n{decls}\nextern const FnEntry {a.module}_table[] = {{\n{rows}\n}};\n'
            f"extern const size_t {a.module}_table_size = {len(lifted)};\n"
            f"extern const char {a.module}_build_id[] = {json.dumps(mod.info.get('module_id', ''))};\n")

    report = {k: (v.most_common() if isinstance(v, collections.Counter) else v) for k, v in stats.items()}
    report["clean_functions"] = len(clean)
    (gen / f"{a.module}_stats.json").write_text(json.dumps(report, indent=1))
    (gen / f"{a.module}_clean.json").write_text(json.dumps(clean))
    s = stats
    print(f"{a.module}: {s['functions']:,} functions, {s['instructions']:,} instructions")
    entries = len(funcs) + len(mod.leaf_returns)
    print(f"  fully supported: {len(clean):,} of {entries:,} entry points ({len(clean) / max(1, entries):.1%})")
    print(f"  jump tables exact {s['jump_tables']:,}, conservative {s['jump_tables_superset']:,}, "
          f"indirect tail calls {s['indirect_tail_calls']:,}")
    print("  most blocking encodings (functions blocked):")
    for name, cnt in s["blocked_by"].most_common(15):
        print(f"    {cnt:7,}  {name}")


if __name__ == "__main__":
    main()
