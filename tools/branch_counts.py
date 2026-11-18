#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Collect ir_branch_counts ELF counters from a child process's ordinary host memory.

The native module ABI stays unchanged. Local object symbols identify each pair
of atomic counters by guest PC and instruction word. This reader runs only in a
requested profiling capture, never in a performance comparison.
"""
import json
import mmap
import os
from pathlib import Path
import re
import struct

SECTION = struct.Struct('<IIQQQQIIQQ')
SYMBOL = struct.Struct('<IBBHQQ')
COUNTERS = struct.Struct('<QQ')
NAME = re.compile(rb'snx_bp_v1_([0-9a-f]+)_([0-9a-f]{8})\Z')


def read_symbols(path):
    """Return the counter objects and the optional build identity from the same ELF."""
    result = []
    identity = None
    with Path(path).open('rb') as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        if data[:6] != b'\x7fELF\x02\x01' or struct.unpack_from('<H', data, 16)[0] != 3:
            raise ValueError('branch collection needs a little-endian ELF64 shared module')
        offset = struct.unpack_from('<Q', data, 40)[0]
        stride, count = struct.unpack_from('<HH', data, 58)
        if stride != SECTION.size or not count or offset + count * stride > len(data):
            raise ValueError('invalid ELF section table for branch counters')
        sections = [SECTION.unpack_from(data, offset + i * stride) for i in range(count)]
        for section in sections:
            if section[1] != 2:  # SHT_SYMTAB, which retains the local object symbols
                continue
            if section[9] != SYMBOL.size or section[5] % SYMBOL.size or section[6] >= count:
                raise ValueError('invalid ELF symbol table for branch counters')
            strings_section = sections[section[6]]
            if section[4] + section[5] > len(data) or strings_section[4] + strings_section[5] > len(data):
                raise ValueError('ELF branch symbol table extends past the file')
            strings = data[strings_section[4]:strings_section[4] + strings_section[5]]
            for at in range(section[4], section[4] + section[5], SYMBOL.size):
                name, info, _, index, address, size = SYMBOL.unpack_from(data, at)
                if info & 15 != 1 or name >= len(strings):  # STT_OBJECT
                    continue
                end = strings.find(b'\0', name)
                symbol = strings[name:end] if end >= 0 else b''
                if symbol == b'snx_branch_profile_identity':
                    if identity is not None or not 0 < index < count or not 1 < size <= 96:
                        raise ValueError('invalid ELF branch profile identity')
                    sec = sections[index]
                    relative = address - sec[3]
                    start = sec[4] + relative
                    raw = data[start:start + size]
                    if not 0 <= relative <= sec[5] - size or len(raw) != size or raw[-1:] != b'\0':
                        raise ValueError('branch profile identity extends past its ELF section')
                    identity = raw[:-1].decode('ascii')
                match = NAME.fullmatch(symbol)
                if not match:
                    continue
                if size != COUNTERS.size or address % 8 or not 0 < index < count or not sections[index][2] & 1:
                    raise ValueError('invalid branch counter object size, alignment or section')
                if not sections[index][3] <= address <= sections[index][3] + sections[index][5] - size:
                    raise ValueError('branch counter object extends past its ELF section')
                result.append((address, int(match[1], 16), int(match[2], 16)))
    if not result:
        raise ValueError('module has no branch counters: recompile with --ir_branch_counts=1 and --layout')
    return sorted(result), identity


def symbols(path):
    return read_symbols(path)[0]


def load_bias(pid, module):
    stat = module.stat()
    bases = set()
    for line in Path(f'/proc/{pid}/maps').read_text().splitlines():
        fields = line.split(maxsplit=5)
        if len(fields) != 6 or int(fields[2], 16) != 0:
            continue
        # A sandbox mount can expose different device numbers through stat and procfs.
        # Both the inode and the resolved file name must still identify our module.
        if int(fields[4]) == stat.st_ino and Path(fields[5]).resolve() == module:
            bases.add(int(fields[0].split('-')[0], 16))
    if len(bases) > 1:
        raise ValueError('branch module has multiple loaded instances')
    return next(iter(bases), None)


def read_counters(pid, base, sites):
    """Coalesce adjacent objects into bounded reads; no guest or GPU memory is inspected."""
    groups = []
    for site in sites:
        address = site[0]
        if not groups or address + COUNTERS.size - groups[-1][0][0] > 65536 or address > groups[-1][-1][0] + 4096:
            groups.append([])
        groups[-1].append(site)
    values = []
    with open(f'/proc/{pid}/mem', 'rb', buffering=0) as memory:
        for group in groups:
            lo, hi = group[0][0], group[-1][0] + COUNTERS.size
            data = os.pread(memory.fileno(), hi - lo, base + lo)
            if len(data) != hi - lo:
                raise OSError('short read of module branch counters')
            values.extend(COUNTERS.unpack_from(data, address - lo) for address, _, _ in group)
    return values


class Capture:
    def __init__(self, module, output, start_seconds=30, module_sha256=None):
        self.module = Path(module).resolve()
        self.output = Path(output)
        self.sites, self.identity = read_symbols(self.module)
        self.start_seconds = start_seconds
        self.module_sha256 = module_sha256
        self.first = None
        self.first_seconds = None
        self.last_seconds = None
        self.last_poll = -float('inf')
        self.last_error = None
        self.samples = 0
        self.reached = 0

    def poll(self, pid, elapsed):
        if elapsed < self.start_seconds or elapsed - self.last_poll < 5:
            return
        self.last_poll = elapsed
        try:
            base = load_bias(pid, self.module)
            if base is None:
                self.last_error = 'instrumented module is not mapped'
                return
            current = read_counters(pid, base, self.sites)
        except OSError as error:
            self.last_error = str(error)
            return
        if self.first is None:
            self.first, self.first_seconds = current, elapsed
            return
        counts = {}
        for (_, pc, word), before, after in zip(self.sites, self.first, current):
            if any(b > a for b, a in zip(before, after)):
                raise ValueError('branch counters went backwards during capture')
            taken, fall = counts.get((pc, word), (0, 0))
            counts[(pc, word)] = (taken + after[0] - before[0], fall + after[1] - before[1])
        self.samples += 1
        self.last_seconds = elapsed
        self.last_error = None
        self.reached = sum(bool(taken or fall) for taken, fall in counts.values())
        text = '# guest_pc instruction_word branch_taken fallthrough\n'
        if self.identity:
            text += f'# snx-branch-profile-v1 {self.identity}\n'
        text += f'# capture_seconds {self.first_seconds:.6f} {self.last_seconds:.6f}\n'
        if self.module_sha256:
            text += f'# module_sha256 {self.module_sha256}\n'
        text += ''.join(f'{pc:x} {word:08x} {taken} {fall}\n'
                        for (pc, word), (taken, fall) in sorted(counts.items()) if taken or fall)
        temporary = self.output.with_suffix('.tmp')
        temporary.write_text(text)
        temporary.replace(self.output)
        metadata = dict(module=str(self.module), module_sha256=self.module_sha256, identity=self.identity,
                        first_seconds=self.first_seconds, last_seconds=self.last_seconds,
                        counter_objects=len(self.sites), reached_sites=self.reached, snapshots=self.samples,
                        branch_executions=sum(taken + fall for taken, fall in counts.values()))
        self.output.with_suffix('.json').write_text(json.dumps(metadata, indent=2) + '\n')

    def finish(self):
        if not self.samples or not self.reached:
            raise ValueError('no executed guest branches were captured' +
                             (': ' + self.last_error if self.last_error else ''))
