#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Merge profile_game.py branch captures from the same game and recompiler.

Use the game's data directory as --data-dir to install the merged profile.
For legacy captures, pass the identity printed by their instrumented recompile.
"""

import argparse
from collections import defaultdict
import os
from pathlib import Path
import re
import tempfile


IDENTITY = re.compile(r'[0-9a-f]{16}-[0-9]+-[0-9]+-[0-9]+-[0-9a-f]{16}-[A-Za-z0-9.+_-]{1,40}')
SITE = re.compile(r'([0-9a-fA-F]{1,16})\s+([0-9a-fA-F]{1,8})\s+([0-9]{1,20})\s+([0-9]{1,20})')
HEADER = '# snx-branch-profile-v1 '


def merge(inputs, explicit_identity):
    sites = defaultdict(lambda: [0, 0])
    identity = explicit_identity
    for path in inputs:
        capture_identity = None
        with path.open(encoding='utf-8') as stream:
            for number, line in enumerate(stream, 1):
                line = line.strip()
                if line.startswith(HEADER):
                    value = line[len(HEADER):]
                    if not IDENTITY.fullmatch(value) or (capture_identity and value != capture_identity):
                        raise ValueError(f'{path}:{number}: invalid or conflicting profile identity')
                    capture_identity = value
                if not line or line.startswith('#'):
                    continue
                match = SITE.fullmatch(line)
                if not match:
                    raise ValueError(f'{path}:{number}: invalid branch count')
                pc, word, taken, fall = match.groups()
                count = sites[int(pc, 16), int(word, 16)]
                count[0] += int(taken)
                count[1] += int(fall)
        if capture_identity is None and explicit_identity is None:
            raise ValueError(f'{path}: no build identity, supply --identity for legacy captures')
        if capture_identity and identity and capture_identity != identity:
            raise ValueError(f'{path}: profile identity differs')
        identity = identity or capture_identity
    sites = {site: counts for site, counts in sites.items() if any(counts)}
    if not 0 < len(sites) <= 1 << 20:
        raise ValueError('merged profile must contain 1 to 1048576 observed branch sites')
    return sites, identity


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--identity')
    parser.add_argument('--data-dir', required=True, type=Path)
    parser.add_argument('captures', nargs='+', type=Path)
    args = parser.parse_args()
    if args.identity is not None and not IDENTITY.fullmatch(args.identity):
        parser.error('expected the guest branch profile identity printed by the recompiler')
    try:
        sites, identity = merge(args.captures, args.identity)
        folder = args.data_dir / 'branch-profiles'
        folder.mkdir(exist_ok=True)
        output = folder / f'{identity}.txt'
        with tempfile.NamedTemporaryFile('w', encoding='ascii', newline='\n', dir=folder, delete=False) as stream:
            temporary = Path(stream.name)
            try:
                stream.write(HEADER + identity + '\n')
                for (pc, word), (taken, fall) in sorted(sites.items()):
                    while max(taken, fall) > 0xffffffff:
                        taken, fall = (taken + 1) // 2, (fall + 1) // 2
                    stream.write(f'{pc:x} {word:08x} {taken} {fall}\n')
                stream.close()
                os.replace(temporary, output)
            finally:
                temporary.unlink(missing_ok=True)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(f'{output} ({len(sites)} branches)')


if __name__ == '__main__':
    main()
