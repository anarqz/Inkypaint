#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
"""Say what is at a fault offset of a Windows game module, in a few lines of text that are safe to send.

Windows Event Viewer names a crash's "Faulting module name" and "Fault offset" (an RVA in that module). This reads
the module on the machine of the player and prints what a developer needs from it, and nothing more:

  - the section that holds the offset, and the module's size and build time,
  - the nearest function names before and after the offset (from the export table and the COFF symbol table, whatever
    the module still has), which are the game's own F_<address> names,
  - the 32 bytes of code at the offset, as hex, to check that the module is the same build.

It does not copy the module or any part of its code beyond those 32 bytes, because the module is the game's code made
on the player's own machine and stays there.

    py tools\\pe-fault-lookup.py "C:\\...\\0100C2500FC20000_code.dll" 0x9f057b4

Run Python in isolated mode (-I) so that it loads nothing from the current folder.
"""
import struct
import sys
import time


def u16(d, o): return struct.unpack_from("<H", d, o)[0]
def u32(d, o): return struct.unpack_from("<I", d, o)[0]


def cstr(d, o, limit=200):
    end = d.find(b"\0", o, o + limit)
    return d[o:end if end >= 0 else o + limit].decode("ascii", "replace")


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    path, rva = argv[1], int(argv[2], 0)
    with open(path, "rb") as f:
        d = f.read()
    if d[:2] != b"MZ":
        print("not a PE module")
        return 1
    pe = u32(d, 0x3C)
    if d[pe:pe + 4] != b"PE\0\0":
        print("not a PE module")
        return 1
    nsec, stamp, symptr, nsym, optsize = u16(d, pe + 6), u32(d, pe + 8), u32(d, pe + 12), u32(d, pe + 16), u16(d, pe + 20)
    opt = pe + 24
    magic = u16(d, opt)
    image_size = u32(d, opt + 56)
    ddir = opt + (112 if magic == 0x20B else 96)
    secs = []
    for i in range(nsec):
        s = opt + optsize + 40 * i
        name = d[s:s + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize, va, rawsize, rawptr = u32(d, s + 8), u32(d, s + 12), u32(d, s + 16), u32(d, s + 20)
        secs.append((name, va, max(vsize, rawsize), rawptr, rawsize))
    print("module %s, %d bytes, image size %#x, built %s UTC, %d sections"
          % (path.rsplit("\\", 1)[-1].rsplit("/", 1)[-1], len(d), image_size,
             time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime(stamp)), nsec))
    holder = None
    for name, va, size, rawptr, rawsize in secs:
        if va <= rva < va + size:
            holder = (name, va, size, rawptr, rawsize)
    if holder:
        print("offset %#x is in section %s (%#x + %#x)" % (rva, holder[0], rva - holder[1], holder[2]))
    else:
        print("offset %#x is in no section" % rva)

    def to_off(r):
        for name, va, size, rawptr, rawsize in secs:
            if va <= r < va + min(size, rawsize or size):
                return rawptr + (r - va)
        return None

    names = []  # (rva, name)
    # exports
    exp_rva, exp_size = u32(d, ddir), u32(d, ddir + 4)
    eo = to_off(exp_rva) if exp_size else None
    if eo is not None:
        nfun, nnames = u32(d, eo + 20), u32(d, eo + 24)
        fun, nam, ord_ = to_off(u32(d, eo + 28)), to_off(u32(d, eo + 32)), to_off(u32(d, eo + 36))
        for i in range(nnames):
            idx = u16(d, ord_ + 2 * i)
            names.append((u32(d, fun + 4 * idx), cstr(d, to_off(u32(d, nam + 4 * i)))))
    # the COFF symbol table, which a module may still carry
    if symptr and nsym:
        strtab = symptr + 18 * nsym
        i = 0
        while i < nsym:
            o = symptr + 18 * i
            value, sect, aux = u32(d, o + 8), u16(d, o + 12), d[o + 17]
            if sect and 0 < sect <= len(secs):
                n8 = d[o:o + 8]
                nm = cstr(d, strtab + u32(d, o + 4)) if n8[:4] == b"\0\0\0\0" else n8.rstrip(b"\0").decode("ascii", "replace")
                names.append((secs[sect - 1][1] + value, nm))
            i += 1 + aux
    names.sort()
    if names:
        before = [n for n in names if n[0] <= rva][-3:]
        after = [n for n in names if n[0] > rva][:2]
        print("%d names in the module (exports and symbols). Nearest to the offset:" % len(names))
        for r, n in before + after:
            print("  %#x %+d  %s" % (r, r - rva, n))
    else:
        print("the module has no export names and no symbol table: the nearest function names are not in it")
    off = to_off(rva)
    if off is not None:
        print("32 bytes at the offset: %s" % d[off:off + 32].hex())
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
