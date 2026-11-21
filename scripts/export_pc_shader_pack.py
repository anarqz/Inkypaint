#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Batch-export nxnative shader packages (shader/pkg/*_lib.bin) to PC Vulkan SPIR-V."""

import argparse
from concurrent.futures import ProcessPoolExecutor, as_completed
import hashlib
import json
import mmap
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


RECORD = b"BTCDBTCD"
CONTROL = bytes.fromhex("34127698")
CS_HEADER = bytes.fromhex("79563412")
DEFAULT_TRANSLATOR = Path(__file__).resolve().parents[1] / "dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate"
STAGE_PREFIXES = ("vs", "ps", "cs", "gs", "hs", "ds")


def load_facts(path: Path | None) -> dict[str, dict]:
    if not path or not path.is_file():
        return {}
    facts: dict[str, dict] = {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) >= 2:
            try:
                facts[parts[0].strip().lower()] = json.loads(parts[1])
            except Exception:
                pass
    return facts


def iter_records(package: Path, stage: str, want_keys: set[str] | None, seen: set[str]):
    with package.open("rb") as stream:
        if package.stat().st_size == 0:
            return
        with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
            pos = data.find(RECORD, 0)
            while pos >= 0:
                nxt = data.find(RECORD, pos + len(RECORD))
                end = nxt if nxt >= 0 else len(data)
                if end - pos >= 0x80:
                    key = data[pos + 8:pos + 16].hex()
                    if key not in seen and (want_keys is None or key in want_keys):
                        rec = bytes(data[pos:end])
                        ci = rec.find(CONTROL, 0x38)
                        if ci > 0x38 and ci + 0x708 <= len(rec):
                            code = rec[0x38:ci]
                            ctl = rec[ci:]
                            c1o, c1t = struct.unpack_from("<2I", ctl, 0x700)
                            constants = rec[0x38 + c1o:0x38 + c1t] if 0 <= c1o <= c1t <= len(code) else b""
                            if stage != "cs":
                                raw_code = code[0x30:]
                            elif code[:4] == CS_HEADER:
                                raw_code = code[0x100:]
                            else:
                                raw_code = code
                            early_z = (stage == "ps" and len(ctl) > 0x718 and ctl[0x718] != 0 and
                                       len(raw_code) >= 0x50 and not (struct.unpack_from("<I", raw_code, 19 * 4)[0] & 2))
                            if len(raw_code) >= 0x40:
                                seen.add(key)
                                yield key, stage, raw_code, constants, early_z
                pos = nxt


def translate_batch(translator: str, out_dir: str,
                    batch: list[tuple[str, str, bytes, bytes, bool, dict | None]]) -> tuple[int, int]:
    ok = 0
    failed = 0
    out_path = Path(out_dir)
    with tempfile.TemporaryDirectory(prefix="inkypaint-spv-") as tmp:
        work = Path(tmp)
        jobs = []
        for key, stage, code, constants, early_z, fact in batch:
            bin_path = work / f"{key}.bin"
            bin_path.write_bytes(code)
            job = {
                "key": key,
                "stage": stage,
                "code": str(bin_path),
                "tex": {},
                "img": {},
                "attr": {},
                "fout": {},
                "c1": constants.hex(),
                "debug": False,
                "reduced": True,
            }
            if early_z:
                job["early_fragment_tests"] = True
            if fact:
                job.update(fact)
            else:
                job["no_facts"] = True
            jobs.append(job)
        jobs_file = work / "jobs.json"
        jobs_file.write_text(json.dumps(jobs), encoding="utf-8")
        subprocess.run([translator, str(jobs_file), str(work)],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
        for key, _, _, constants, _, _ in batch:
            spv = work / f"{key}.spv"
            if spv.exists() and spv.stat().st_size >= 20:
                (out_path / f"{key}.spv").write_bytes(spv.read_bytes())
                res = work / f"{key}.res.json"
                if res.exists():
                    (out_path / f"{key}.res.json").write_bytes(res.read_bytes())
                if constants:
                    (out_path / f"{key}.c1").write_bytes(constants)
                ok += 1
            else:
                failed += 1
    return ok, failed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pkg_dir", type=Path, help="shader/pkg directory from an nxnative build")
    parser.add_argument("out_dir", type=Path, help="output directory for <key>.spv files (DM_PC_SHADER_DIR)")
    parser.add_argument("--translator", type=Path, default=DEFAULT_TRANSLATOR, help="path to dmsh_xlate")
    parser.add_argument("--jobs", "-j", type=int, default=os.cpu_count() or 4, help="parallel translator workers")
    parser.add_argument("--batch-size", type=int, default=32, help="shaders per dmsh_xlate invocation")
    parser.add_argument("--keys", type=Path, default=None, help="optional file of 16-hex shader keys (or pso_user.tsv)")
    parser.add_argument("--facts", type=Path, default=None, help="optional shader_facts.tsv from the game profile")
    parser.add_argument("--limit", type=int, default=0, help="export at most N shaders (0 = all)")
    parser.add_argument("--force", action="store_true", help="re-export shaders that already exist in out_dir")
    args = parser.parse_args()

    translator = args.translator.resolve()
    if not translator.is_file():
        parser.exit(1, f"Translator not found: {translator}\n")
    args.out_dir.mkdir(parents=True, exist_ok=True)

    want_keys: set[str] | None = None
    if args.keys:
        want_keys = set()
        for line in args.keys.read_text(encoding="utf-8", errors="replace").splitlines():
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            parts = s.split("\t")
            k = parts[1] if parts[0] == "S" and len(parts) >= 2 else parts[0]
            k = k.split("_")[0].strip().lower()
            if len(k) == 16:
                want_keys.add(k)

    facts = load_facts(args.facts)
    pending: list[tuple[str, str, bytes, bytes, bool, dict | None]] = []
    seen: set[str] = set()
    skipped = 0
    for pkg in sorted(args.pkg_dir.glob("*.bin")):
        stage = pkg.name.split("_", 1)[0].lower()
        if stage not in STAGE_PREFIXES:
            continue
        for key, st, raw_code, constants, early_z in iter_records(pkg, stage, want_keys, seen):
            if not args.force and (args.out_dir / f"{key}.spv").is_file():
                skipped += 1
                continue
            pending.append((key, st, raw_code, constants, early_z, facts.get(key)))
            if args.limit and len(pending) >= args.limit:
                break
        if args.limit and len(pending) >= args.limit:
            break

    if not pending:
        print(f"Nothing to export ({skipped} already present in {args.out_dir})")
        return

    batches = [pending[i:i + args.batch_size] for i in range(0, len(pending), args.batch_size)]
    exported = 0
    failed = 0
    workers = max(1, min(args.jobs, len(batches)))
    with ProcessPoolExecutor(max_workers=workers) as pool:
        futs = [pool.submit(translate_batch, str(translator), str(args.out_dir), b) for b in batches]
        for fut in as_completed(futs):
            ok, bad = fut.result()
            exported += ok
            failed += bad
    print(f"Exported {exported} SPIR-V shaders to {args.out_dir} (skipped {skipped}, failed {failed})")


if __name__ == "__main__":
    main()
