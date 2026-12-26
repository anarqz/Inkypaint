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
from secrets import token_hex
import struct
import subprocess
import sys
import tempfile


RECORD = b"BTCDBTCD"
CONTROL = bytes.fromhex("34127698")
CS_HEADER = bytes.fromhex("79563412")
DEFAULT_TRANSLATOR = Path(__file__).resolve().parents[1] / "dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate"
STAGE_PREFIXES = ("vs", "ps", "cs", "gs", "hs", "ds")
VK_PIPELINE_CACHE_HEADER_SIZE = struct.calcsize("<4I16s")
# Bump whenever dmsh_xlate SPIR-V translation fixes require re-exporting existing shader packs.
# v2: keep nested Else { If } in AstOptimizer for SPIR-V so ElseIf branches are not orphaned.
SPV_EXPORT_VERSION = "2"


SHADER_PACK_NAME = "shaders.pack"
SHADER_PACK_MAGIC = b"DMSPVPK1"
SHADER_PACK_VERSION = 1


def _fnv1a64(data: bytes) -> int:
    h = 0xcbf29ce484222325
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def write_shader_pack(out_dir: Path) -> int:
    """Write out_dir/shaders.pack from the loose <key>.spv/.res.json/.c1 files (format in
    dm/pc/vulkan/shader_pack.h), so the runtime opens one file instead of three per shader.
    Streams one shader at a time; temp file + replace. Returns the entry count."""
    try:
        stamp = (out_dir / ".spv-version").read_text(encoding="utf-8").strip().encode()[:256]
    except OSError:
        stamp = b""
    keys = []
    for p in out_dir.iterdir():
        n = p.name
        if len(n) == 20 and n.endswith(".spv") and all(c in "0123456789abcdef" for c in n[:16]):
            keys.append(n[:16])
    keys.sort()
    tmp = out_dir / (SHADER_PACK_NAME + ".tmp")
    index = bytearray()
    try:
        with open(tmp, "wb") as f:
            f.write(b"\0" * 36 + stamp)
            pos = 36 + len(stamp)
            for k in keys:
                spv = (out_dir / f"{k}.spv").read_bytes()
                if len(spv) < 20 or len(spv) % 4:
                    continue
                parts = [spv]
                for ext in (".res.json", ".c1"):
                    try:
                        parts.append((out_dir / f"{k}{ext}").read_bytes())
                    except OSError:
                        parts.append(b"")
                for b in parts:
                    f.write(b)
                index += struct.pack("<QQIIII", int(k, 16), pos, len(parts[0]), len(parts[1]), len(parts[2]), 0)
                pos += sum(len(b) for b in parts)
            f.write(index)
            f.seek(0)
            # the index checksum in pure Python costs ~1 s per 30k entries
            f.write(SHADER_PACK_MAGIC + struct.pack("<IIQQI", SHADER_PACK_VERSION, len(index) // 32, pos,
                                                    _fnv1a64(bytes(index)), len(stamp)))
        os.replace(tmp, out_dir / SHADER_PACK_NAME)
    except BaseException:
        tmp.unlink(missing_ok=True)
        raise
    return len(index) // 32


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
                "nvn_draw_point_size": stage == "vs",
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


def prewarm_pipelines(args):
    runner = args.prewarm_runner.resolve()
    linked = args.prewarm_linked.resolve()
    romfs = args.prewarm_romfs.resolve()
    shaders = args.out_dir.resolve()
    cache = (args.pipeline_cache or shaders / "vk-pipeline.cache").resolve()
    stamp = cache.with_suffix(cache.suffix + ".prewarm-v2")
    log = cache.with_suffix(cache.suffix + ".prewarm.log")
    cache.parent.mkdir(parents=True, exist_ok=True)

    command = [str(runner), str(linked), "--boot"]
    inputs = [runner, romfs]
    if args.prewarm_profile:
        profile = args.prewarm_profile.resolve()
        command.append(str(profile))
        inputs.append(profile)
    inputs.extend(path for path in linked.iterdir() if path.suffix in {".img", ".tsv"})
    inputs.extend(path for path in shaders.iterdir() if path.suffix in {".spv", ".json", ".c1"})

    # Size and mtime let a shader export or linked executable rebuild invalidate the warmup.
    digest = hashlib.sha256(f"pc-pipeline-prewarm-1\n{args.prewarm_frames}\n".encode())
    for path in sorted(inputs):
        info = path.stat()
        digest.update(f"{path}\t{info.st_size}\t{info.st_mtime_ns}\n".encode())
    env = os.environ.copy()
    for name in ("DM_OPMODE", "DM_NVN_API", "DM_PC_PUSH_DESC", "DM_PC_NO_HOST_MEM",
                 "DM_PC_NO_PIPELINE_LIBRARIES", "DM_PC_NO_ATTACHMENT_FEEDBACK"):
        digest.update(f"{name}={env.get(name, '')}\n".encode())
    signature = digest.hexdigest().encode("ascii")
    env.pop("DM_PC_PREWARM_REUSE", None)
    env.pop("DM_PC_NO_VULKAN", None)
    if not args.force:
        try:
            if stamp.read_bytes().strip() == signature:
                env["DM_PC_PREWARM_REUSE"] = "1"
        except OSError:
            pass

    print(f"Preparing the local Vulkan pipeline cache at {cache}", flush=True)
    with tempfile.TemporaryDirectory(prefix="inkypaint-prewarm-", dir=cache.parent) as tmp:
        env.update(DM_ROMFS=str(romfs), DM_PC_SHADER_DIR=str(shaders), DM_PC_PIPELINE_CACHE=str(cache),
                   DM_PC_PREWARM_FRAMES=str(args.prewarm_frames), DM_PC_ASYNC_PIPELINES="0",
                   DM_PC_NO_AUDIO="1", DM_SAVE=str(Path(tmp) / "save"))
        with log.open("wb") as stream:
            result = subprocess.run(command, cwd=linked.parent, env=env, stdout=stream,
                                    stderr=subprocess.STDOUT, timeout=args.prewarm_timeout)
        summary = next((line for line in reversed(log.read_text(encoding="utf-8", errors="replace").splitlines())
                        if line.startswith("[PC Vulkan] pipeline prewarm ")), "")
        if result.returncode or not summary.startswith(("[PC Vulkan] pipeline prewarm complete",
                                                          "[PC Vulkan] pipeline prewarm reused")):
            raise RuntimeError(f"Vulkan pipeline prewarm did not finish. See {log}")
        if not cache.is_file() or cache.stat().st_size <= VK_PIPELINE_CACHE_HEADER_SIZE:
            raise RuntimeError(f"The Vulkan driver did not produce a reusable pipeline cache. See {log}")
    # Create the stamp beside its destination so it inherits the cache directory's
    # permissions. Moving it out of the private save directory can retain that ACL.
    pending_stamp = stamp.with_name(f"{stamp.name}.{token_hex(8)}.tmp")
    try:
        with pending_stamp.open("xb") as stream:
            stream.write(signature + b"\n")
        pending_stamp.replace(stamp)
    finally:
        pending_stamp.unlink(missing_ok=True)
    print(summary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pkg_dir", type=Path, help="shader/pkg directory from an nxnative build")
    parser.add_argument("out_dir", type=Path, help="output directory for <key>.spv files (DM_PC_SHADER_DIR)")
    parser.add_argument("--translator", type=Path, default=DEFAULT_TRANSLATOR, help="path to dmsh_xlate")
    parser.add_argument("--jobs", "-j", type=int, default=os.cpu_count() or 4, help="parallel translator workers")
    parser.add_argument("--batch-size", type=int, default=128, help="shaders per dmsh_xlate invocation")
    parser.add_argument("--keys", type=Path, default=None, help="optional file of 16-hex shader keys (or pso_user.tsv)")
    parser.add_argument("--facts", type=Path, default=None, help="optional shader_facts.tsv from the game profile")
    parser.add_argument("--limit", type=int, default=0, help="export at most N shaders (0 = all)")
    parser.add_argument("--force", action="store_true", help="re-export shaders that already exist in out_dir")
    parser.add_argument("--prewarm-runner", type=Path, help="built inkypaint-aot-run to prewarm on the build GPU after export")
    parser.add_argument("--prewarm-linked", type=Path, help="linked directory for the game's x86-64 runner")
    parser.add_argument("--prewarm-romfs", type=Path, help="RomFS image for the prewarm boot")
    parser.add_argument("--prewarm-profile", type=Path, help="optional game.tsv for the prewarm boot")
    parser.add_argument("--prewarm-frames", type=int, default=2300, help="number of game presents to prewarm")
    parser.add_argument("--prewarm-timeout", type=int, default=900, help="seconds allowed for the prewarm boot")
    parser.add_argument("--pipeline-cache", type=Path, help="prewarm cache output (default: out_dir/vk-pipeline.cache)")
    args = parser.parse_args()
    if args.prewarm_runner and (not args.prewarm_linked or not args.prewarm_romfs):
        parser.error("--prewarm-runner requires --prewarm-linked and --prewarm-romfs")
    if args.prewarm_frames <= 0 or args.prewarm_timeout <= 0:
        parser.error("prewarm frames and timeout must be positive")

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
    version_file = args.out_dir / ".spv-version"
    full_export = want_keys is None and not args.limit
    stamp_current = False
    try:
        stamp_current = version_file.read_text(encoding="utf-8").strip() == SPV_EXPORT_VERSION
    except OSError:
        stamp_current = False
    force_export = args.force or (full_export and not stamp_current)
    if force_export and not args.force and full_export:
        print(f"Shader export format updated to v{SPV_EXPORT_VERSION}; refreshing existing SPIR-V files...", flush=True)

    pending: list[tuple[str, str, bytes, bytes, bool, dict | None]] = []
    seen: set[str] = set()
    skipped = 0
    for pkg in sorted(args.pkg_dir.glob("*.bin")):
        stage = pkg.name.split("_", 1)[0].lower()
        if stage not in STAGE_PREFIXES:
            continue
        for key, st, raw_code, constants, early_z in iter_records(pkg, stage, want_keys, seen):
            if not force_export and (args.out_dir / f"{key}.spv").is_file():
                skipped += 1
                continue
            pending.append((key, st, raw_code, constants, early_z, facts.get(key)))
            if args.limit and len(pending) >= args.limit:
                break
        if args.limit and len(pending) >= args.limit:
            break

    failed = 0
    if pending:
        total_pending = len(pending)
        batches = [pending[i:i + args.batch_size] for i in range(0, total_pending, args.batch_size)]
        exported = 0
        done_batches = 0
        workers = max(1, min(args.jobs, len(batches)))
        with ProcessPoolExecutor(max_workers=workers) as pool:
            futs = [pool.submit(translate_batch, str(translator), str(args.out_dir), b) for b in batches]
            for fut in as_completed(futs):
                ok, bad = fut.result()
                exported += ok
                failed += bad
                done_batches += 1
                if done_batches == len(batches) or done_batches % max(1, len(batches) // 20) == 0:
                    print(f"Translated {exported + failed}/{total_pending} SPIR-V shaders...", flush=True)
        print(f"Exported {exported} SPIR-V shaders to {args.out_dir} (skipped {skipped}, failed {failed})", flush=True)
    else:
        print(f"Nothing to export ({skipped} already present in {args.out_dir})")

    if pending:
        # Rewritten loose files may differ from the pack's copies; the runtime reads the pack first.
        (args.out_dir / SHADER_PACK_NAME).unlink(missing_ok=True)

    if full_export and failed == 0 and (pending or skipped):
        try:
            version_file.write_text(SPV_EXPORT_VERSION + "\n", encoding="utf-8")
        except OSError:
            pass
        if pending or not (args.out_dir / SHADER_PACK_NAME).is_file():
            try:
                n = write_shader_pack(args.out_dir)
                print(f"Wrote {SHADER_PACK_NAME} ({n} shaders)", flush=True)
            except OSError as err:
                # Only a load-time cache: the runtime reads loose files and builds the pack itself.
                print(f"Warning: {SHADER_PACK_NAME} not written ({err})", flush=True)

    if args.prewarm_runner:
        if failed or not (pending or skipped):
            parser.exit(1, "A successful shader export is required for pipeline prewarm.\n")
        try:
            prewarm_pipelines(args)
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as err:
            parser.exit(1, f"Pipeline prewarm failed: {err}\n")


if __name__ == "__main__":
    main()
