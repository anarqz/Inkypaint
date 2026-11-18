#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Make a startup seed from pipelines encountered in every supplied cold-cache run.

Supply independent captures of the same fixed route, with matching cache keys.
Keep each cache's .vkshipped file alongside it so shipped shader references can
be resolved. The result is a self-contained local, game-derived shader cache.
Install it under GAME_data/pipeline-warmup/ with the input cache's basename.
"""

import argparse
import hashlib
import mmap
import os
from pathlib import Path
import re
import struct
import tempfile

from prepare_pipeline_probe import MAX_BYTES, checksum, decompress, header, records, shader


def pad(payload):
    return payload + bytes(-len(payload) % 8)


def record(kind, payload):
    payload = pad(payload)
    check = checksum(kind, payload)
    return struct.pack('<IIQ', kind, len(payload), check) + payload, check


def capture(path, expected_key=None, keep_payloads=False):
    shipped = path.with_suffix('.vkshipped')
    try:
        stream = shipped.open('rb')
    except FileNotFoundError:
        return capture_records(path, expected_key, keep_payloads, None)
    with stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as contents:
        return capture_records(path, expected_key, keep_payloads, contents)


def shipped_shader(contents, start, offset, expected):
    if contents is None or offset < start or offset % 8 or len(contents) - offset < 16:
        return None
    kind, size, check = struct.unpack_from('<IIQ', contents, offset)
    if (kind not in (1, 7) or check != expected or size % 8 or
            size > min(MAX_BYTES, len(contents) - offset - 16)):
        return None
    payload = contents[offset + 16:offset + 16 + size]
    return (kind, payload) if checksum(kind, payload) == check else None


def capture_records(path, expected_key, keep_payloads, shipped_data):
    data = path.read_bytes()
    key, start = header(data)
    if expected_key is not None and key != expected_key:
        raise ValueError(f'{path}: incompatible game pipeline cache key')
    size_match = re.search(r' sizes=\d+,(\d+)(?: |$)', key)
    key_match = re.search(r' sizes=(\d+),\d+,64,\d+;', key)
    if not size_match or not key_match:
        raise ValueError(f'{path}: unknown shader or pipeline layout')
    shader_size, pipe_size = int(size_match[1]), int(key_match[1])
    shipped = path.with_suffix('.vkshipped')
    shipped_start = 0
    if shipped_data is not None:
        ship_key, shipped_start = header(shipped_data)
        if ship_key != key:
            shipped_data = None

    shaders = [(0, None)]
    pipelines, payloads = {}, {}
    for kind, payload, check, _ in records(data, start):
        if kind in (1, 4):
            resolved = payload
            if kind == 4:
                offset, expected = struct.unpack('<QQ', payload)
                ref = shipped_shader(shipped_data, shipped_start, offset, expected)
                resolved = None
                if ref:
                    resolved = ref[1]
                    if ref[0] == 7:
                        if len(resolved) < shader_size + 8:
                            raise ValueError(f'{shipped}: incomplete compressed shader')
                        raw, packed = struct.unpack_from('<II', resolved, shader_size)
                        if packed > len(resolved) - shader_size - 8:
                            raise ValueError(f'{shipped}: invalid compressed shader range')
                        frame = resolved[shader_size + 8:shader_size + 8 + packed]
                        resolved = resolved[:shader_size] + decompress(frame, raw)
            digest = None
            if resolved is not None:
                shader(resolved, shader_size)
                reads, words = struct.unpack_from('<II', resolved, 36)
                resolved = resolved[:shader_size + reads * 16 + words * 4]
                digest = hashlib.sha256(resolved).digest()
                if keep_payloads:
                    payloads.setdefault(digest, resolved)
            shaders.append((check, digest))
        elif kind == 2:
            if len(payload) < 64:
                raise ValueError(f'{path}: incomplete pipeline record')
            checks = struct.unpack_from('<5Q', payload)
            ids = struct.unpack_from('<5I', payload, 40)
            size = struct.unpack_from('<I', payload, 60)[0]
            if size != pipe_size or not 0 <= len(payload) - 64 - size < 8 or any(payload[64:104]):
                raise ValueError(f'{path}: invalid pipeline record')
            if not ids[0] or any(i >= len(shaders) or shaders[i][0] != h or shaders[i][1] is None
                                 for i, h in zip(ids, checks) if i):
                continue
            stages = tuple(shaders[i][1] for i in ids)
            key_bytes = payload[64:64 + size]
            signature = hashlib.sha256(b'\x02' + key_bytes + b''.join(stage or bytes(32) for stage in stages)).digest()
            pipelines[signature] = (kind, key_bytes, stages) if keep_payloads else None
        elif kind == 8:
            if len(payload) < 40:
                raise ValueError(f'{path}: incomplete compute pipeline record')
            reads, key_bytes, code_bytes = struct.unpack_from('<III', payload, 28)
            size = 40 + reads * 16 + ((key_bytes + 7) & ~7) + code_bytes
            if not 0 <= len(payload) - size < 8:
                raise ValueError(f'{path}: invalid compute pipeline record')
            payload = payload[:size]
            signature = hashlib.sha256(b'\x08' + payload).digest()
            pipelines[signature] = (kind, payload, ()) if keep_payloads else None
    return key, pipelines, payloads


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--limit', type=int, help='keep this many recurring keys, in first-capture order')
    parser.add_argument('caches', type=Path, nargs='+')
    args = parser.parse_args()
    if len(args.caches) < 2 or (args.limit is not None and args.limit < 1):
        parser.error('supply two or more cold-cache runs and a positive limit if given')
    try:
        paths = [p.resolve(strict=True) for p in args.caches]
        protected = paths + [path.with_suffix('.vkshipped').resolve() for path in paths]
        if len(set(paths)) != len(paths) or args.out.resolve() in protected:
            raise ValueError('each input and the output must be a distinct file')
        key, first, payloads = capture(paths[0], keep_payloads=True)
        for path in paths[1:]:
            _, current, _ = capture(path, key)
            first = {sig: entry for sig, entry in first.items() if sig in current}
        chosen = list(first.values())[:args.limit]
        if not chosen:
            raise ValueError('captures have no complete pipelines in common')
        encoded = key.encode()
        shader_records = {None: (0, 0)}
        with tempfile.NamedTemporaryFile(dir=args.out.parent, delete=False) as stream:
            temporary = Path(stream.name)
            try:
                stream.write(pad(b'SNXVKSH\n' + struct.pack('<II', 3, len(encoded)) + encoded))
                for kind, pipeline, stages in chosen:
                    for stage in stages:
                        if stage not in shader_records:
                            data, check = record(1, payloads[stage])
                            shader_records[stage] = (len(shader_records), check)
                            stream.write(data)
                    if kind == 2:
                        ids, checks = zip(*(shader_records[stage] for stage in stages))
                        pipeline = struct.pack('<5Q6I', *checks, *ids, len(pipeline)) + pipeline
                    data, _ = record(kind, pipeline)
                    stream.write(data)
                    if stream.tell() > MAX_BYTES:
                        raise ValueError('startup seed exceeds the shader cache limit, use --limit')
                stream.close()
                os.replace(temporary, args.out)
            finally:
                temporary.unlink(missing_ok=True)
    except (OSError, ValueError, struct.error) as error:
        parser.error(str(error))
    print(f'{args.out} ({len(chosen)} recurring pipelines, {len(shader_records) - 1} shaders)')


if __name__ == '__main__':
    main()
