# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
"""Grid0+ ExeFS patches, using Inkypaint's NSO image offset convention."""
from pathlib import Path

TITLE_ID = '0100C2500FC20000'
BUILD_ID = '28C4287AEE36F7499DA60F3E68B54C70DA382D75'
NSO_HEADER_SIZE = 0x100


def from_mods(mods):
    paths = sorted(Path(mods).glob(f'grid0plus-*/exefs/{BUILD_ID}.ips'))
    if not paths:
        raise ValueError(f'no Grid0+ patches for Splatoon 3 11.3.0 in {mods}')
    return paths


def records(data):
    if data.startswith(b'PATCH'):
        marker = b'EOF'
    elif data.startswith(b'IPS32'):
        marker = b'EEOF'
    else:
        raise ValueError('expected PATCH or IPS32 magic')
    width = len(marker)
    cursor = 5

    def take(size):
        nonlocal cursor
        result = data[cursor:cursor + size]
        if len(result) != size:
            raise ValueError('truncated IPS patch')
        cursor += size
        return result

    while True:
        address = take(width)
        if address == marker:
            if cursor != len(data):
                raise ValueError('unexpected data after IPS end marker')
            return
        offset = int.from_bytes(address, 'big') - NSO_HEADER_SIZE
        size = int.from_bytes(take(2), 'big')
        if size:
            yield offset, take(size)
        else:
            count = int.from_bytes(take(2), 'big')
            if not count:
                raise ValueError('empty IPS run')
            yield offset, take(1) * count


def cuts(module, paths):
    """Return nxnative rewriter cuts for a build-matched Splatoon 3 main NSO."""
    if module.build_id[:20].hex().upper() != BUILD_ID or any(module.build_id[20:]):
        raise ValueError('Grid0+ patches require Splatoon 3 11.3.0')
    result = []
    changed = set()
    for path in map(Path, paths):
        try:
            for offset, replacement in records(path.read_bytes()):
                end = offset + len(replacement)
                if offset < 0 or end > module.text_end or offset % 4 or len(replacement) % 4:
                    raise ValueError(f'invalid code range {offset:#x}..{end:#x}')
                words = set(range(offset, end, 4))
                if changed & words:
                    raise ValueError(f'overlapping Grid0+ code change at {offset:#x}')
                changed.update(words)
                result.append((offset, module.image[offset:end].hex(), replacement.hex(), path.parent.parent.name))
        except ValueError as error:
            raise ValueError(f'{path}: {error}') from error
    if not result:
        raise ValueError('no Grid0+ code changes found')
    return result
