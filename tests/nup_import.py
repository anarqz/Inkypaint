#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic NUP v1 fixtures, independent of any game dump or decryption keys."""
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

TITLE = 0x0400380020056000
COMPRESSED = bytes.fromhex("28b52ffd601404a5000068757064617465642d6d61696e2d010004c13fbf")
UPDATED_MAIN = b"updated-main-" * 100


def archive(packages):
    dirs, files, records = [], [], []
    for number, package in enumerate(packages):
        root = len(dirs)
        dirs.append([f"package{number}", []])
        paths = {"": root}
        for path, data in package["files"].items():
            pieces = path.split("/")
            parent = ""
            for piece in pieces[:-1]:
                current = parent + "/" + piece
                if current not in paths:
                    paths[current] = len(dirs)
                    dirs.append([piece, []])
                    dirs[paths[parent]][1].append((True, paths[current]))
                parent = current
            index = len(files)
            compressed = isinstance(data, tuple)
            raw, payload = data if compressed else (data, data)
            files.append([pieces[-1], raw, payload, int(compressed)])
            dirs[paths[parent]][1].append((False, index))
        records.append((package.get("title", TITLE), root, paths.get("/exefs", 0xFFFFFFFF),
                        paths.get("/romfs", 0xFFFFFFFF), package.get("version", 0),
                        package.get("kind", 0), package.get("flags", 0)))
    pool = bytearray()
    def string(text):
        encoded = text.encode("utf-8")
        index = len(pool)
        pool.extend(encoded)
        return index, len(encoded)
    children, dir_records = [], []
    for name, items in dirs:
        first = len(children)
        items.sort(key=lambda child: (dirs[child[1]][0] if child[0] else files[child[1]][0]).encode())
        children.extend(index if directory else len(dirs) + index for directory, index in items)
        dir_records.append(struct.pack("<IIIIQ", *string(name), first, len(items), 0))
    names = [string(file[0]) for file in files]
    pool_at = 48 + len(records) * 64 + len(dirs) * 24 + len(files) * 80 + len(children) * 4
    toc_size = pool_at + len(pool)
    blob = (128 + toc_size + 15) & ~15
    payloads = bytearray()
    file_records = []
    for name, (_, raw, payload, codec) in zip(names, files):
        if raw:
            payloads.extend(b"\0" * ((-(blob + len(payloads))) % 16))
            offset = blob + len(payloads)
            payloads.extend(payload)
        else:
            offset = 0
        record = bytearray(80)
        struct.pack_into("<IIQQQ", record, 0, *name, len(raw), offset, len(payload))
        record[32:64] = hashlib.sha256(raw).digest()
        record[64] = codec
        file_records.append(record)
    toc = bytearray(48)
    struct.pack_into("<4sIQQQQQ", toc, 0, b"TOC\1", len(records), len(dirs), len(files), pool_at, len(pool), 0)
    for record in records:
        p = bytearray(64)
        struct.pack_into("<QIIIIBB", p, 0, *record)
        toc.extend(p)
    toc.extend(b"".join(dir_records))
    toc.extend(b"".join(file_records))
    toc.extend(struct.pack("<" + "I" * len(children), *children))
    toc.extend(pool)
    header = bytearray(128)
    struct.pack_into("<4sHHQQ", header, 0, b"NUP\1", 128, 1, 128, len(toc))
    header[24:56] = hashlib.sha256(toc).digest()
    struct.pack_into("<QQII", header, 56, blob, blob + len(payloads), len(records), 0)
    return header + toc + b"\0" * (blob - 128 - len(toc)) + payloads


def modify_toc(data, edit):
    data = bytearray(data)
    size = struct.unpack_from("<Q", data, 16)[0]
    edit(data)
    data[24:56] = hashlib.sha256(data[128:128 + size]).digest()
    return data


def main():
    executable = str(Path(sys.argv[1]).resolve())
    runtime = len(sys.argv) > 2 and sys.argv[2] == "--runtime"
    base = {"files": {"exefs/main": b"base-main", "exefs/sdk": b"base-sdk", "romfs/old": b"old", "romfs/empty": b"", "romfs/nested/β.bin": b"hello"}}
    update = {"kind": 1, "title": TITLE + 0x800, "version": 65536,
              "files": {"exefs/main": (UPDATED_MAIN, COMPRESSED), "romfs/new": b"new"}}
    with tempfile.TemporaryDirectory(prefix="inky-nup-") as temporary:
        root = Path(temporary)
        def run(label, data, success):
            source = root / (label + ".nup")
            output = root / (label + "-out")
            source.write_bytes(data)
            args = [executable, "--data", str(root / "data"), "-x", str(source), "--out", str(output)] if runtime else [executable, str(source), str(output)]
            result = subprocess.run(args, capture_output=True, timeout=30)
            assert (result.returncode == 0) == success, (label, result.returncode, result.stderr.decode(errors="replace"))
            assert source.read_bytes() == data, "Importer modified the original"
            if not success:
                assert not output.exists(), label
                assert not list(root.glob(output.name + ".extracting-*")), label
            return output
        valid = archive([base])
        output = run("raw", valid, True)
        assert (output / "romfs/nested/β.bin").read_bytes() == b"hello"
        assert (output / "romfs/empty").stat().st_size == 0
        # An existing output is never replaced, even by a valid archive.
        sentinel = output / "kept"
        sentinel.write_bytes(b"keep")
        args = [executable, "--data", str(root / "data"), "-x", str(root / "raw.nup"), "--out", str(output)] if runtime else [executable, str(root / "raw.nup"), str(output)]
        assert subprocess.run(args, capture_output=True, timeout=30).returncode != 0
        assert sentinel.read_bytes() == b"keep"
        # A pre-existing staging path belongs to its owner, even if it is a file or dangling link.
        occupied = root / "occupied-out.extracting-0"
        occupied.write_bytes(b"keep staging file")
        run("occupied", valid, True)
        assert occupied.read_bytes() == b"keep staging file"
        occupied.unlink()
        if sys.platform != "win32":
            link = root / "link-out"
            link.symlink_to(root / "missing-target")
            source = root / "raw.nup"
            args = [executable, "--data", str(root / "data"), "-x", str(source), "--out", str(link)] if runtime else [executable, str(source), str(link)]
            assert subprocess.run(args, capture_output=True, timeout=30).returncode != 0
            assert link.is_symlink() and not link.exists()
        older = dict(update, version=1, files={"exefs/main": b"older", "romfs/old-update": b"stale"})
        output = run("updated", archive([base, update, older]), True)
        assert (output / "exefs/main").read_bytes() == UPDATED_MAIN
        assert (output / "exefs/sdk").read_bytes() == b"base-sdk"
        assert (output / "romfs/new").read_bytes() == b"new"
        assert not (output / "romfs/old").exists() and not (output / "romfs/old-update").exists()
        bad_hash = bytearray(valid); bad_hash[24] ^= 1
        run("table-hash", bad_hash, False)
        bad_payload = bytearray(valid); bad_payload[-1] ^= 1
        run("payload-hash", bad_payload, False)
        run("truncated", valid[:-1], False)
        run("magic", b"BAD!" + valid[4:], False)
        run("version", valid[:3] + b"\2" + valid[4:], False)
        run("other-game", archive([dict(base, title=TITLE + 0x10000)]), False)
        run("update-only", archive([dict(update, flags=1)]), False)
        run("duplicate-update", archive([base, update, update]), False)
        run("dlc", archive([base, {"kind": 2, "files": {"romfs/a": b"a"}}]), False)
        run("path-traversal", archive([{"files": {"exefs/main": b"main", "romfs/../outside": b"no"}}]), False)
        run("case-collision", archive([{"files": {"exefs/main": b"main", "romfs/Name": b"a", "romfs/name": b"b"}}]), False)
        file_at = 128 + 48 + 64 + 4 * 24  # base fixture has root, exefs, romfs, nested
        run("codec", modify_toc(valid, lambda data: data.__setitem__(file_at + 64, 2)), False)
        run("extent", modify_toc(valid, lambda data: struct.pack_into("<Q", data, file_at + 16, 16)), False)
        run("name-bounds", modify_toc(valid, lambda data: struct.pack_into("<I", data, file_at, 0xFFFFFFFF)), False)
        run("tree-cycle", modify_toc(valid, lambda data: struct.pack_into("<I", data, file_at + 5 * 80, 0)), False)
        # Identical extents are legal deduplication; partial overlaps are not.
        shared = archive([{"files": {"exefs/main": b"same", "romfs/a": b"same"}}])
        shared_at = 128 + 48 + 64 + 3 * 24
        first_extent = struct.unpack_from("<Q", shared, shared_at + 16)[0]
        shared = modify_toc(shared, lambda data: struct.pack_into("<Q", data, shared_at + 80 + 16, first_extent))
        output = run("dedup", shared, True)
        assert (output / "romfs/a").read_bytes() == b"same"
        run("overlap", modify_toc(valid, lambda data: struct.pack_into("<Q", data, file_at + 80 + 16, struct.unpack_from("<Q", data, file_at + 16)[0])), False)
        # Optional package metadata lives in the blob region and is not a file payload.
        metadata = bytearray(valid)
        meta_at = len(metadata)
        metadata.extend(struct.pack("<HHI", 4, 0, 5) + b"1.0.0")
        struct.pack_into("<Q", metadata, 64, len(metadata))
        metadata = modify_toc(metadata, lambda data: struct.pack_into("<QI", data, 128 + 48 + 32, meta_at, 13))
        run("metadata", metadata, True)
        broken = bytearray(archive([base, update]))
        updated_file_at = 128 + 48 + 2 * 64 + 7 * 24
        compressed_at = struct.unpack_from("<Q", broken, updated_file_at + 5 * 80 + 16)[0]
        broken[compressed_at + 5] ^= 0xFF
        run("compressed-corrupt", broken, False)
        assert not (root / "outside").exists()
    print("PASS NUP raw/zstd, newest update, hashes, bounds, traversal, collisions and atomic output")


if __name__ == "__main__":
    main()
