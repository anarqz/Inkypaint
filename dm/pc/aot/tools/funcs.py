# SPDX-License-Identifier: GPL-3.0-or-later
# Adapted from kart-recomp v0.2.1. See dm/pc/README.md for provenance.
"""Function discovery from the .eh_frame unwind tables plus direct call targets.

Usage: python funcs.py <out dir> <module>

Every function compiled with unwind info has an FDE giving its exact [start, end).
Call targets and exports that fall outside any FDE are added as size-unknown functions
(the lifter bounds them by the next known start). Writes <module>.funcs.json.
"""
import bisect
import json
import mmap
import struct
import sys
from pathlib import Path



class Reader:
    def __init__(self, img):
        self.img = img

    def uleb(self, a):
        v = shift = 0
        while True:
            b = self.img[a]
            a += 1
            v |= (b & 0x7F) << shift
            shift += 7
            if not b & 0x80:
                return v, a

    def sleb(self, a):
        v = shift = 0
        while True:
            b = self.img[a]
            a += 1
            v |= (b & 0x7F) << shift
            shift += 7
            if not b & 0x80:
                if b & 0x40:
                    v -= 1 << shift
                return v, a

    def encoded(self, a, enc, datarel=0):
        """Read a DW_EH_PE encoded pointer at a. Returns (value, next)."""
        if enc == 0xFF:
            return None, a
        fmt = enc & 0x0F
        app = enc & 0x70
        if fmt == 0x00:
            v, n = struct.unpack_from("<Q", self.img, a)[0], a + 8
        elif fmt == 0x01:
            v, n = self.uleb(a)
        elif fmt == 0x02:
            v, n = struct.unpack_from("<H", self.img, a)[0], a + 2
        elif fmt == 0x03:
            v, n = struct.unpack_from("<I", self.img, a)[0], a + 4
        elif fmt == 0x04:
            v, n = struct.unpack_from("<Q", self.img, a)[0], a + 8
        elif fmt == 0x09:
            v, n = self.sleb(a)
        elif fmt == 0x0A:
            v, n = struct.unpack_from("<h", self.img, a)[0], a + 2
        elif fmt == 0x0B:
            v, n = struct.unpack_from("<i", self.img, a)[0], a + 4
        elif fmt == 0x0C:
            v, n = struct.unpack_from("<q", self.img, a)[0], a + 8
        else:
            raise ValueError(f"unsupported pointer encoding {enc:#x}")
        if app == 0x10:
            v += a
        elif app == 0x30:
            v += datarel
        elif app != 0:
            raise ValueError(f"unsupported pointer application {enc:#x}")
        return v & 0xFFFFFFFFFFFFFFFF, n


def parse_eh_frame(img, hdr):
    r = Reader(img)
    version, ptr_enc, count_enc, table_enc = img[hdr:hdr + 4]
    if version != 1:
        raise ValueError("unexpected eh_frame_hdr version")
    eh_frame, a = r.encoded(hdr + 4, ptr_enc, hdr)
    count, a = r.encoded(a, count_enc, hdr)

    cies = {}
    funcs = {}
    for _ in range(count):
        _, a = r.encoded(a, table_enc, hdr)
        fde, a = r.encoded(a, table_enc, hdr)
        length = struct.unpack_from("<I", img, fde)[0]
        cie_ptr_pos = fde + 4
        cie = cie_ptr_pos - struct.unpack_from("<I", img, cie_ptr_pos)[0]
        if cie not in cies:
            cies[cie] = parse_cie(r, img, cie)
        enc = cies[cie]
        start, p = r.encoded(fde + 8, enc)
        size, _ = r.encoded(p, enc & 0x0F)
        funcs[start] = size
    return eh_frame, funcs


def parse_cie(r, img, cie):
    """Return the FDE pointer encoding declared by the CIE's 'R' augmentation."""
    p = cie + 8 + 1  # length, id, version
    aug_end = img.find(b"\0", p)
    if aug_end < 0:
        raise ValueError("unterminated CIE augmentation")
    aug = img[p:aug_end].decode()
    p = aug_end + 1
    _, p = r.uleb(p)  # code alignment
    _, p = r.sleb(p)  # data alignment
    _, p = r.uleb(p)  # return address register
    if not aug.startswith("z"):
        return 0x00
    _, p = r.uleb(p)  # augmentation data length
    for ch in aug[1:]:
        if ch == "R":
            return img[p]
        if ch == "P":
            penc = img[p]
            _, p = r.encoded(p + 1, penc)
        elif ch in "LB":
            p += 1
    return 0x00


def code_targets(info, img, t0, t1):
    """Code addresses the module takes as values: function pointers in data (RELR and RELATIVE
    relocations, addresses formed by adr / adrp+add, and direct branch targets."""
    out = set()
    branches = set()
    for where in info.get("relr", []):
        v = struct.unpack_from("<Q", img, where)[0]
        if t0 <= v < t1 and not v & 3:
            out.add(v)
    for r in info["relocations"]:
        if r["type"] == "RELATIVE" and t0 <= r["addend"] < t1 and not r["addend"] & 3:
            out.add(r["addend"])
    with memoryview(img) as image, image[t0:t1] as text:
        for i, (w,) in enumerate(struct.iter_unpack("<I", text)):
            pc = t0 + i * 4
            if w >> 26 in (0b000101, 0b100101):
                target, _ = branch_target(w, pc)
                if t0 <= target < t1:
                    branches.add(target)
                continue
            if w & 0x9F000000 == 0x10000000:  # adr
                imm = ((w >> 5) & 0x7FFFF) << 2 | (w >> 29) & 3
                v = pc + (imm - (1 << 21) if imm & (1 << 20) else imm)
            elif w & 0x9F000000 == 0x90000000 and pc + 4 < t1:  # adrp + add rd, rd, #imm
                rd = w & 0x1F
                nxt = struct.unpack_from("<I", img, pc + 4)[0]
                if nxt & 0xFFC00000 != 0x91000000 or nxt & 0x1F != rd or (nxt >> 5) & 0x1F != rd:
                    continue
                imm = ((w >> 5) & 0x7FFFF) << 2 | (w >> 29) & 3
                page = (pc & ~0xFFF) + ((imm - (1 << 21) if imm & (1 << 20) else imm) << 12)
                v = page + ((nxt >> 10) & 0xFFF)
            else:
                continue
            if t0 <= v < t1 and not v & 3:
                out.add(v)
    return out, branches


def branch_target(w, pc):
    """Target of b / bl / b.cond / cbz / cbnz / tbz / tbnz, with a flag for bl."""
    if w >> 26 in (0b000101, 0b100101):
        off = w & 0x3FFFFFF
        return pc + ((off - (1 << 26)) if off & (1 << 25) else off) * 4, w >> 31
    if w & 0xFF000010 == 0x54000000 or w & 0x7E000000 == 0x34000000:  # b.cond, cbz/cbnz
        off = (w >> 5) & 0x7FFFF
        return pc + ((off - (1 << 19)) if off & (1 << 18) else off) * 4, 0
    if w & 0x7E000000 == 0x36000000:  # tbz/tbnz
        off = (w >> 5) & 0x3FFF
        return pc + ((off - (1 << 14)) if off & (1 << 13) else off) * 4, 0
    return None, 0


def assign_regions(img, funcs):
    """Group code without unwind info into multi-entry regions.

    Such code (PLT stubs, outlined helpers, hand-written assembly) can branch between what look
    like separate functions. A run of contiguous entries is cut at every entry no internal branch
    crosses; each piece with several entries gets a "region" id (its first entry) and is lifted as
    one C++ function, so every internal branch stays a goto. Calls and tail calls to entries do
    not prevent cuts: they are emitted as calls either way.
    """
    i = 0
    while i < len(funcs):
        if funcs[i]["eh"]:
            i += 1
            continue
        j = i
        while j + 1 < len(funcs) and not funcs[j + 1]["eh"] and funcs[j]["addr"] + funcs[j]["size"] == funcs[j + 1]["addr"]:
            j += 1
        run = funcs[i:j + 1]
        lo, hi = run[0]["addr"], run[-1]["addr"] + run[-1]["size"]
        entries = [f["addr"] for f in run]
        entry_set = set(entries)
        crossing = [0] * (len(entries) + 1)
        for pc in range(lo, hi, 4):
            word = struct.unpack_from("<I", img, pc)[0]
            t, is_call = branch_target(word, pc)
            if t is None or is_call or not (lo <= t < hi):
                continue
            if t in entry_set and word >> 26 == 0b000101:
                continue  # tail call to an entry
            a, b = sorted((pc, t))
            crossing[bisect.bisect_right(entries, a)] += 1
            crossing[bisect.bisect_right(entries, b)] -= 1
        depth, region = 0, None
        for f, change in zip(run, crossing):
            depth += change
            if not depth:
                region = f["addr"]
            f["region"] = region
        i = j + 1
    # Single-entry pieces are ordinary functions.
    count = {}
    for f in funcs:
        if "region" in f:
            count[f["region"]] = count.get(f["region"], 0) + 1
    for f in funcs:
        if "region" in f and count[f["region"]] == 1:
            del f["region"]


def collect_extra_entries(img, funcs, t0, t1):
    """Record cross-function branch targets that land inside another function (e.g. IPS code-cave
    patches that detour out of a function and branch back into its interior or mid-cave).

    Storing them as `extra_entries` on the enclosing function preserves existing chunk boundaries
    while generating multi-entry switch dispatchers and table entries for every reachable target.
    """
    all_starts = [f["addr"] for f in funcs]
    start_set = set(all_starts)
    extra_map = {}
    for f in funcs:
        lo = f["addr"]
        hi = lo + f["size"]
        f_reg = f.get("region")
        for pc in range(lo, hi, 4):
            word = struct.unpack_from("<I", img, pc)[0]
            t, is_call = branch_target(word, pc)
            if t is None or is_call or not (t0 <= t < t1) or (t & 3):
                continue
            if lo <= t < hi or t in start_set:
                continue
            idx = bisect.bisect_right(all_starts, t) - 1
            if idx < 0:
                continue
            g = funcs[idx]
            if not (g["addr"] < t < g["addr"] + g["size"]):
                continue
            if f_reg is not None and g.get("region") == f_reg:
                continue  # already lifted in the same multi-entry region
            extra_map.setdefault(idx, set()).add(t)
    total = 0
    for idx, targets in extra_map.items():
        funcs[idx]["extra_entries"] = sorted(targets)
        total += len(targets)
    if total:
        print(f"  {total:,} cross-function interior branch entries across {len(extra_map):,} functions")


def discover(out, name, img):
    info = json.loads((out / f"{name}.json").read_text())
    text = next(s for s in info["segments"] if s["name"] == "text")
    t0, t1 = text["addr"], text["addr"] + text["size"]

    _, fde_funcs = parse_eh_frame(img, info["mod0"]["eh_frame_hdr_start"])
    pointers, candidates = code_targets(info, img, t0, t1)
    candidates.update(s["value"] for s in info["symbols"] if s["defined"] and s["type"] == "FUNC")
    candidates.update(info["init_array"])
    candidates.update(info["fini_array"])
    hints = out / f"{name}.functions.json"
    if hints.exists():
        candidates.update(int(x, 16) for x in json.loads(hints.read_text()))

    starts = sorted(fde_funcs)
    ends = [s + fde_funcs[s] for s in starts]
    # Lazily bound imports (no BIND_NOW): until rtld binds a JUMP_SLOT, its GOT word holds the PLT header's address
    # (PLT0, which calls rtld's resolver), so the first call through a slot lands there. Nothing branches to PLT0
    # directly; in 1.0.0's main it started a function by chance, in 1.8.0's it was taken into the padding before it.
    for r in info["relocations"]:
        if r["type"] == "JUMP_SLOT":
            v = struct.unpack_from("<Q", img, r["offset"])[0]
            if t0 <= v < t1:
                pointers.add(v)

    def inside_fde(c):
        i = bisect.bisect_right(starts, c) - 1
        return i >= 0 and c < ends[i]

    extra = []
    for c in sorted(candidates | pointers):
        if c in fde_funcs or not (t0 <= c < t1) or inside_fde(c) or c & 3:
            continue  # internal branch, or a pointer/call into the middle of a known function
        extra.append(c)
    print(f"  {len(pointers):,} code pointers (relocations, adr/adrp), "
          f"{len(set(extra) - candidates):,} of them new entry points")

    names = {s["value"]: s["name"] for s in info["symbols"] if s["defined"] and s["type"] == "FUNC" and s["name"]}
    all_starts = sorted(set(starts) | set(extra))
    funcs = []
    for i, s in enumerate(all_starts):
        size = fde_funcs.get(s)
        nxt = all_starts[i + 1] if i + 1 < len(all_starts) else t1
        entry = {"addr": s, "size": size if size is not None else nxt - s, "eh": size is not None}
        if s in names:
            entry["name"] = names[s]
        funcs.append(entry)
    assign_regions(img, funcs)
    collect_extra_entries(img, funcs, t0, t1)

    covered = sum(f["size"] for f in funcs)
    (out / f"{name}.funcs.json").write_text(json.dumps(funcs))
    print(f"{name}: {len(fde_funcs):,} functions from unwind info, {len(extra):,} extra from call targets/exports")
    print(f"  total {len(funcs):,} functions covering {covered / (t1 - t0):.1%} of text")
    sizes = sorted(f["size"] for f in funcs)
    print(f"  size: median {sizes[len(sizes) // 2]} B, p99 {sizes[len(sizes) * 99 // 100]} B, max {sizes[-1]:,} B")


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    out, name = Path(sys.argv[1]), sys.argv[2]
    with (out / f"{name}.img").open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as img:
        discover(out, name, img)


if __name__ == "__main__":
    main()
