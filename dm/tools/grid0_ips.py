# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
"""Grid0+ ExeFS patches, using Inkypaint's NSO image offset convention."""
from pathlib import Path

TITLE_ID = '0100C2500FC20000'
BUILD_ID = '90550D9101B015325E1A1C2D4195ADB462422D52'
SUPPORTED_BUILDS = {
    '90550D9101B015325E1A1C2D4195ADB462422D52': '12.0.1',
    '28C4287AEE36F7499DA60F3E68B54C70DA382D75': '11.3.0',
}
NSO_HEADER_SIZE = 0x100


def supported_versions_text():
    return ' or '.join(SUPPORTED_BUILDS.values())


def match_build_id(module_id):
    if isinstance(module_id, (bytes, bytearray)):
        head = module_id[:20].hex().upper()
        tail_nonzero = any(module_id[20:])
    else:
        text = str(module_id).strip().upper()
        head = text[:40]
        tail_nonzero = any(c != '0' for c in text[40:])
    if tail_nonzero or head not in SUPPORTED_BUILDS:
        raise ValueError(f'Grid0+ patches require Splatoon 3 {supported_versions_text()}')
    return head


def from_mods(mods, build_id=None):
    bid = match_build_id(build_id) if build_id is not None else BUILD_ID
    paths = sorted(Path(mods).glob(f'grid0plus-*/exefs/{bid}.ips'))
    if not paths:
        ver = SUPPORTED_BUILDS.get(bid, bid)
        raise ValueError(f'no Grid0+ patches for Splatoon 3 {ver} in {mods}')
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
    match_build_id(module.build_id)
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


def is_exefs_module_file(name: str) -> bool:
    if name in ('rtld', 'main', 'sdk', 'main.npdm'):
        return True
    return name.startswith('subsdk') and len(name) > 6 and name[6:].isdigit()


def is_patch_file(name: str) -> bool:
    low = name.lower()
    return not name.startswith('.') and (low.endswith('.ips') or low.endswith('.pchtxt'))


def collect_enabled_mods(mods_dir, mods_off: str = ''):
    root = Path(mods_dir)
    if not root.is_dir():
        return []
    disabled = {item for item in (mods_off or '').split('/') if item}
    mods = []
    for entry in root.iterdir():
        if entry.is_symlink() or not entry.is_dir():
            continue
        name = entry.name
        if not name or name.startswith('.') or name in disabled:
            continue
        mods.append(entry)
    mods.sort(key=lambda p: p.name.encode('utf-8'))
    return mods


def _fnv1a(h: int, data: bytes) -> int:
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    return h


def _hash_mod_file(h: int, name: str, path: Path) -> int:
    data = path.read_bytes()
    h = _fnv1a(h, name.encode('utf-8') + b'\x00')
    h = _fnv1a(h, len(data).to_bytes(8, 'little'))
    return _fnv1a(h, data)


def mods_exefs_stamp(mods_dir, mods_off: str = '') -> str:
    """Compute the exact 16-hex FNV-1a ExeFS stamp matching ModFiles::stamp / snx_mods_stamp."""
    exefs_dirs = []
    for mod in collect_enabled_mods(mods_dir, mods_off):
        exefs = mod / 'exefs'
        if not exefs.is_symlink() and exefs.is_dir():
            exefs_dirs.append(exefs)
    by_name: dict[str, Path] = {}
    for d in exefs_dirs:
        for entry in d.iterdir():
            if entry.is_file() and is_exefs_module_file(entry.name):
                by_name[entry.name] = entry
    h = 0xcbf29ce484222325
    count = 0
    for name in sorted(by_name.keys(), key=lambda s: s.encode('utf-8')):
        h = _hash_mod_file(h, name, by_name[name])
        count += 1
    for d in exefs_dirs:
        entries = sorted(d.iterdir(), key=lambda p: p.name.encode('utf-8'))
        for entry in entries:
            if entry.is_file() and is_patch_file(entry.name):
                h = _hash_mod_file(h, entry.name, entry)
                count += 1
    return f'{h:016x}' if count else ''


def pchtxt_records(text: str, module_build_id: str):
    """Parse IPSwitch .pchtxt patch text for a module whose hex build ID matches @nsobid-."""
    want_bid = str(module_build_id).strip().upper()
    want_short = want_bid[:40]
    nsobid_ok = False
    enabled = False
    offset_shift = 0
    for raw_line in text.splitlines():
        line = raw_line.split('//', 1)[0].strip()
        if not line:
            continue
        low = line.lower()
        if low.startswith('@nsobid-'):
            bid = line[8:].strip().upper()
            nsobid_ok = (bid == want_bid) or (bid[:40] == want_short and all(c == '0' for c in bid[40:]))
            continue
        if low == '@stop':
            break
        if low == '@enabled':
            enabled = True
            continue
        if low == '@disabled':
            enabled = False
            continue
        if low.startswith('@flag'):
            parts = line.split()
            if len(parts) >= 3 and parts[1].lower() == 'offset_shift':
                offset_shift = int(parts[2], 0)
            continue
        if line.startswith('@') or not nsobid_ok or not enabled:
            continue
        parts = line.split()
        if len(parts) < 2:
            continue
        try:
            off = int(parts[0], 16) + offset_shift - NSO_HEADER_SIZE
            payload = bytes.fromhex(''.join(parts[1:]))
        except ValueError:
            continue
        if payload:
            yield off, payload
