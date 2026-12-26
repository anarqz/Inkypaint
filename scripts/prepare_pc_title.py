#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unified Windows/PC title preparation driver for Inkypaint nxnative.

Extracts Switch NSP/XCI files (or uses an already-extracted directory), splits NVN shaders,
applies optional GRID0+ IPS patches, lifts & compiles the x86-64 AOT + Vulkan runner, exports
SPIR-V shaders, copies standalone runtime DLLs, and optionally prewarms the Vulkan pipeline cache.
"""

import argparse
import glob
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import time


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent
TITLE_ID = "0100C2500FC20000"

RUNTIME_DLL_PATTERNS = (
    "libssl-*.dll",
    "libcrypto-*.dll",
    "glfw3.dll",
    "SDL3.dll",
    "libc++.dll",
    "libunwind.dll",
    "libwinpthread-1.dll",
    "libgcc_s_*.dll",
    "libstdc++-6.dll",
    "zlib1.dll",
)


class Reporter:
    def __init__(self, json_mode: bool):
        self.json_mode = json_mode
        self.stage_index = 0
        self.stage_total = 1

    def emit(self, ev: str, **fields):
        if self.json_mode:
            payload = {"ev": ev, "t": round(time.time(), 3), **fields}
            print(json.dumps(payload, ensure_ascii=False), flush=True)
        else:
            if ev == "stage":
                print(f"[{fields.get('k', '?')}/{fields.get('n', '?')}] {fields.get('name', '')}: {fields.get('detail', '')}", flush=True)
            elif ev == "log":
                print(fields.get("msg", ""), flush=True)
            elif ev == "error":
                print(f"ERROR: {fields.get('msg', '')}", file=sys.stderr, flush=True)

    def stage(self, k: int, n: int, name: str, detail: str = "", frac: float | None = None):
        self.stage_index = k
        self.stage_total = n
        self.emit("stage", k=k, n=n, name=name, detail=detail, frac=frac)

    def progress(self, frac: float, detail: str = ""):
        self.emit("progress", k=self.stage_index, n=self.stage_total,
                  frac=max(0.0, min(1.0, frac)), detail=detail)

    def log(self, msg: str):
        self.emit("log", msg=msg)


def find_toolchain_bin(explicit: Path | None) -> Path | None:
    candidates: list[Path] = []
    if explicit:
        candidates.append(explicit / "bin")
        candidates.append(explicit)
    # Bundled layout: <app>/toolchain/bin relative to <app>/nxnative/scripts/prepare_pc_title.py
    app_root = REPO_ROOT.parent
    candidates.append(app_root / "toolchain" / "bin")
    candidates.append(REPO_ROOT / "toolchain" / "bin")
    if sys.platform == "win32":
        candidates.append(Path(r"C:\msys64\clang64\bin"))
    else:
        candidates.extend([Path("/usr/local/bin"), Path("/usr/bin")])
    for c in candidates:
        if (c / "clang++.exe").is_file() and (c / "cmake.exe").is_file():
            return c.resolve()
        if (c / "clang++").is_file() and (c / "cmake").is_file():
            return c.resolve()
    # On Linux/macOS, clang++ and cmake may live in different PATH directories (e.g. /usr/bin + /usr/local/bin).
    if sys.platform != "win32":
        cxx = shutil.which("clang++") or shutil.which("g++")
        cmk = shutil.which("cmake")
        if cxx and cmk:
            return Path(cxx).resolve().parent
    return None


def find_tool(explicit: Path | None, name: str, fallback_rel: list[Path]) -> Path | None:
    if explicit and explicit.is_file():
        return explicit.resolve()
    app_root = REPO_ROOT.parent
    ext = ".exe" if sys.platform == "win32" else ""
    candidates = [
        app_root / "tools" / f"{name}{ext}",
        REPO_ROOT / "tools" / f"{name}{ext}",
        *fallback_rel,
    ]
    for c in candidates:
        if c.is_file():
            return c.resolve()
    found = shutil.which(name)
    return Path(found).resolve() if found else None


def build_env(toolchain_bin: Path | None) -> dict[str, str]:
    env = os.environ.copy()
    if sys.platform != "win32":
        appdir = env.get("APPDIR", "")
        strip_prefixes: list[str] = []
        if appdir:
            strip_prefixes.append(appdir.rstrip("/"))
            try:
                canon = str(Path(appdir).resolve()).rstrip("/")
                if canon and canon not in strip_prefixes:
                    strip_prefixes.append(canon)
            except OSError:
                pass
        def is_appimage_path(val: str) -> bool:
            if not val:
                return False
            if "/.mount_" in val:
                return True
            return any(val == p or val.startswith(p + "/") for p in strip_prefixes)

        ld = env.get("LD_LIBRARY_PATH", "")
        if ld:
            kept = [p for p in ld.split(":") if p and not is_appimage_path(p)]
            if kept:
                env["LD_LIBRARY_PATH"] = ":".join(kept)
            else:
                env.pop("LD_LIBRARY_PATH", None)
        for var in ("PYTHONHOME", "PYTHONPATH", "SSL_CERT_FILE", "SSL_CERT_DIR", "OPENSSL_CONF"):
            if is_appimage_path(env.get(var, "")):
                env.pop(var, None)
    if toolchain_bin:
        tc_root = toolchain_bin.parent
        is_system_unix = sys.platform != "win32" and tc_root in (Path("/usr"), Path("/usr/local"), Path("/"))
        if not is_system_unix:
            is_portable_linux = sys.platform.startswith("linux") and (
                (tc_root / "zig" / "zig").is_file() or (tc_root / "lib" / "libvulkan.so").is_file()
            )
            if is_portable_linux:
                # Isolate the bundled Linux portable toolchain completely from host compiler,
                # linker, pkg-config, OpenSSL, CMake, and AppImage environment variables.
                for var in (
                    "CC", "CXX", "AR", "RANLIB", "LD", "NM", "STRIP", "OBJCOPY",
                    "CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS",
                    "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "LIBRARY_PATH",
                    "PKG_CONFIG_PATH", "PKG_CONFIG_LIBDIR", "PKG_CONFIG_SYSROOT_DIR",
                    "CMAKE_TOOLCHAIN_FILE", "CMAKE_MAKE_PROGRAM", "CMAKE_GENERATOR",
                    "CMAKE_C_FLAGS", "CMAKE_CXX_FLAGS", "CMAKE_INCLUDE_PATH",
                    "CMAKE_LIBRARY_PATH", "CMAKE_SYSTEM_PREFIX_PATH",
                    "OPENSSL_CONF", "OPENSSL_ENGINES", "OPENSSL_MODULES",
                    "SSL_CERT_FILE", "SSL_CERT_DIR",
                    "LD_LIBRARY_PATH", "LD_PRELOAD",
                ):
                    env.pop(var, None)
                env["PATH"] = f"{toolchain_bin}:/usr/bin:/bin"
            else:
                env["PATH"] = str(toolchain_bin) + os.pathsep + env.get("PATH", "")
            env["CMAKE_PREFIX_PATH"] = str(tc_root)
            if (tc_root / "include").is_dir():
                env["OPENSSL_ROOT_DIR"] = str(tc_root)
            # Ensure bundled Python finds its stdlib cleanly on portable installs.
            # (python-build-standalone locates its own stdlib relative to tc_root/python/bin/python3.)
            if not (tc_root / "python").is_dir():
                py_lib = tc_root / "lib"
                if list(py_lib.glob("python3.*")):
                    env.setdefault("PYTHONHOME", str(tc_root))
            # Point Zig's compiler cache at a writable location (AppImage mounts are read-only).
            if (tc_root / "zig" / "zig").is_file():
                xdg_cache = Path(env.get("XDG_CACHE_HOME") or (Path.home() / ".cache"))
                zig_cache = xdg_cache / "inkypaint" / "zig-cache"
                zig_cache.mkdir(parents=True, exist_ok=True)
                env["ZIG_GLOBAL_CACHE_DIR"] = str(zig_cache)
                env["ZIG_LOCAL_CACHE_DIR"] = str(zig_cache)
    return env


# nx_extract's lines for a package whose files fail the NCA's hash check (dm/tools/nx_extract/Program.cs, Report). Only this case can be
# continued with --allow-damaged: a truncated or malformed container, or a filesystem whose own tables fail the check, cannot be read either way.
DAMAGED_FILE_RE = re.compile(r"^\[RED\] hash check failed: (.+)$")
DAMAGED_STOP_RE = re.compile(r"^\[RED\] the NSP is damaged: (\d+) files fail the NCA's hash check")
DAMAGED_LIST_CAP = 200
DAMAGED_RECORD = "damaged-files.txt"   # in extract/: one RomFS path per line, written by an --allow-damaged extraction that had damaged files


class PackageDamaged(RuntimeError):
    """Files of the package fail the NCA's hash check; extracting again with --allow-damaged writes them as read."""
    def __init__(self, count: int, files: list[str]):
        super().__init__(f"{count} files of the game package fail the NCA's hash check (an incomplete copy or a broken download). "
                         "Copy or download the NSP again, or run again with --allow-damaged to use them as they are.")
        self.count, self.files = count, files


def damaged_files(lines: list[str]) -> list[str]:
    return [m.group(1).strip() for m in (DAMAGED_FILE_RE.match(l) for l in lines) if m]


def run_extract(cmd: list[str], env: dict[str, str], rep: Reporter, allow_damaged: bool) -> list[str]:
    """Runs one nx_extract extraction; returns the files it wrote as read (--allow-damaged), or raises PackageDamaged when it stopped on them."""
    if allow_damaged:
        cmd = [*cmd, "--allow-damaged"]
    lines: list[str] = []
    try:
        run_step(cmd, env, rep, lines=lines)
    except RuntimeError:
        stop = next((m for m in (DAMAGED_STOP_RE.match(l) for l in lines) if m), None)
        if stop and not allow_damaged:
            raise PackageDamaged(int(stop.group(1)), damaged_files(lines)) from None
        raise
    return damaged_files(lines)


def write_damaged_record(extract_dir: Path, files: list[str], rep: Reporter):
    record = extract_dir / DAMAGED_RECORD
    if files:
        record.write_text("".join(f + "\n" for f in files), encoding="utf-8")
        rep.log(f"[RED] {len(files)} damaged files were extracted as read (--allow-damaged); listed in {record}")
    else:
        record.unlink(missing_ok=True)


def run_step(cmd: list[str], env: dict[str, str], rep: Reporter, cwd: Path | None = None, lines: list[str] | None = None):
    rep.log("+ " + " ".join(cmd))
    proc = subprocess.Popen(
        cmd,
        cwd=str(cwd) if cwd else None,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    assert proc.stdout is not None
    tail: list[str] = []
    for raw in proc.stdout:
        line = raw.rstrip("\r\n")
        if line:
            if lines is not None:
                lines.append(line)
            tail.append(line)
            if len(tail) > 80:
                tail.pop(0)
            rep.log(line)
    rc = proc.wait()
    if rc != 0:
        msg = ""
        error_markers = (
            "CMake Error",
            "Could NOT find",
            "Could not find",
            "fatal error:",
            "error:",
            "undefined reference",
            "No such file",
        )
        for i in range(len(tail) - 1, -1, -1):
            if any(m in tail[i] for m in error_markers):
                # Include the following detail line for multi-line CMake Error blocks.
                snippet = [tail[i]]
                if i + 1 < len(tail) and not tail[i + 1].startswith(("Call Stack", "--", "Traceback", "subprocess.")):
                    snippet.append(tail[i + 1])
                msg = " | ".join(snippet)
                break
        if not msg:
            msg = tail[-1] if tail else f"Command exited with code {rc}"
        raise RuntimeError(f"{Path(cmd[0]).name} failed (exit {rc}): {msg}")


def copy_runtime_dlls(toolchain_bin: Path | None, dest_dir: Path, rep: Reporter):
    if sys.platform != "win32" or not toolchain_bin or not toolchain_bin.is_dir():
        return
    copied = 0
    for pattern in RUNTIME_DLL_PATTERNS:
        for src_str in glob.glob(os.path.join(glob.escape(str(toolchain_bin)), pattern)):
            src = Path(src_str)
            dst = dest_dir / src.name
            if not dst.exists() or dst.stat().st_size != src.stat().st_size:
                shutil.copy2(src, dst)
                copied += 1
    if copied:
        rep.log(f"Copied {copied} runtime DLL(s) beside inkypaint-aot-run.exe")


def ensure_profile(work_dir: Path, rep: Reporter) -> Path:
    profile_dir = work_dir / "profile" / TITLE_ID
    profile_file = profile_dir / "game.tsv"
    repo_profile = REPO_ROOT / "dm" / "games" / TITLE_ID / "game.tsv"
    if not repo_profile.is_file():
        if profile_file.is_file():
            return profile_file
        raise RuntimeError(f"Splatoon 3 profile missing: {repo_profile}")
    if profile_file.is_file() and profile_file.read_bytes() == repo_profile.read_bytes():
        return profile_file
    profile_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(repo_profile, profile_file)
    rep.log(f"Installed game profile to {profile_file}")
    return profile_file


def read_nso_build_id(nso_path: Path) -> str:
    try:
        with nso_path.open("rb") as f:
            hdr = f.read(0x60)
        if len(hdr) >= 0x60 and hdr[:4] == b"NSO0":
            return hdr[0x40:0x54].hex().upper()
    except OSError:
        pass
    return ""


def check_toolchain(args, rep: Reporter) -> int:
    tc_bin = find_toolchain_bin(args.toolchain_dir)
    nx_extract = find_tool(args.nx_extract, "nx_extract", [
        REPO_ROOT / "dm/tools/nx_extract_bin/nx_extract.exe",
        REPO_ROOT.parent / "nxnative-scratch/nx-extract/nx_extract.exe",
    ])
    dmsh_xlate = find_tool(args.dmsh_xlate, "dmsh_xlate", [
        REPO_ROOT / "dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate.exe",
        REPO_ROOT.parent / "nxnative-scratch/dmsh-xlate/dmsh_xlate.exe",
    ])
    info = {
        "python": sys.executable,
        "toolchain_bin": str(tc_bin) if tc_bin else "",
        "clangxx": str(tc_bin / ("clang++.exe" if sys.platform == "win32" else "clang++")) if tc_bin else "",
        "cmake": str(tc_bin / ("cmake.exe" if sys.platform == "win32" else "cmake")) if tc_bin else "",
        "ninja": str(tc_bin / ("ninja.exe" if sys.platform == "win32" else "ninja")) if tc_bin else "",
        "nx_extract": str(nx_extract) if nx_extract else "",
        "dmsh_xlate": str(dmsh_xlate) if dmsh_xlate else "",
        "repo_root": str(REPO_ROOT),
    }
    missing = [k for k in ("toolchain_bin", "nx_extract", "dmsh_xlate") if not info[k]]
    if args.progress == "json":
        print(json.dumps({"ev": "toolchain", "ok": not missing, "missing": missing, **info}), flush=True)
    else:
        for k, v in info.items():
            print(f"{k}: {v or '(missing)'}")
        if missing:
            print(f"Missing: {', '.join(missing)}", file=sys.stderr)
    return 0 if not missing else 1


def discover_aoc_sources(aoc_dir: Path) -> list[Path]:
    """Return sorted list of extracted DLC RomFS images (<idx>.img) or directories (<idx>/)."""
    if not aoc_dir.is_dir():
        return []
    by_idx: dict[int, Path] = {}
    for entry in sorted(aoc_dir.iterdir(), key=lambda p: p.name):
        name = entry.name
        if entry.is_file() and name.endswith(".img") and name[:-4].isdigit():
            idx = int(name[:-4])
            if 0 < idx <= 2000:
                by_idx[idx] = entry
        elif entry.is_dir() and name.isdigit():
            idx = int(name)
            if 0 < idx <= 2000 and idx not in by_idx:
                by_idx[idx] = entry
    return [by_idx[k] for k in sorted(by_idx)]


def aoc_shader_stamp(aoc_sources: list[Path]) -> str:
    parts: list[str] = []
    for p in aoc_sources:
        try:
            if p.is_file():
                st = p.stat()
                parts.append(f"{p.name}:{st.st_size}:{int(st.st_mtime)}")
            else:
                parts.append(f"{p.name}:dir")
        except OSError:
            parts.append(p.name)
    return "|".join(parts)


def extract_dlc_packages(nx_extract: Path, keys: Path, dlc_paths: list[Path],
                         aoc_dir: Path, env: dict[str, str], rep: Reporter,
                         allow_damaged: bool = False, damaged: list[str] | None = None) -> list[Path]:
    """Inspect DLC NSP/NSZ/XCI packages with nx_extract --contents and extract each AddOnContent
    RomFS image into <aoc_dir>/<index>.img."""
    valid_dlcs = [p.resolve() for p in dlc_paths if p and p.is_file()]
    if not valid_dlcs:
        return []
    aoc_dir.mkdir(parents=True, exist_ok=True)
    probe = subprocess.run(
        [str(nx_extract), str(keys.resolve()), "--contents", *[str(p) for p in valid_dlcs]],
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if probe.stdout:
        for line in probe.stdout.splitlines():
            if line.strip():
                rep.log(line)
    if probe.returncode not in (0, 5):
        detail = (probe.stderr or probe.stdout or f"exit {probe.returncode}").strip()
        raise RuntimeError(f"nx_extract --contents failed for DLC package(s): {detail}")

    base_group = int(TITLE_ID, 16) & ~0x1FFF
    jobs: list[tuple[Path, int, int]] = []
    cur_pkg: Path | None = None
    for raw in probe.stdout.splitlines():
        parts = raw.strip().split()
        if len(parts) >= 3 and parts[0] == "package" and parts[1].isdigit():
            idx = int(parts[1])
            cur_pkg = valid_dlcs[idx] if 0 <= idx < len(valid_dlcs) else None
        elif len(parts) >= 4 and parts[0] == "content" and parts[1] == "AddOnContent" and cur_pkg is not None:
            try:
                tid = int(parts[2], 16)
            except ValueError:
                continue
            dlc_index = tid & 0xFFF
            if dlc_index <= 0:
                continue
            if (tid & ~0x1FFF) != base_group:
                rep.log(f"Skipping unrelated DLC {tid:016x} in {cur_pkg.name}")
                continue
            jobs.append((cur_pkg, tid, dlc_index))

    if not jobs:
        # Fallback: single-DLC NSP whose CNMT couldn't be listed or used non-standard meta; try direct --aoc.
        for pkg in valid_dlcs:
            import re as _re
            m = _re.search(r"0100[0-9a-fA-F]{12}", pkg.name)
            tid = int(m.group(0), 16) if m else 0
            dlc_index = (tid & 0xFFF) if tid else 1
            jobs.append((pkg, tid, dlc_index if dlc_index > 0 else 1))

    extracted: list[Path] = []
    seen_indices: set[int] = set()
    for pkg, tid, dlc_index in jobs:
        if dlc_index in seen_indices:
            continue
        seen_indices.add(dlc_index)
        out_img = aoc_dir / f"{dlc_index}.img"
        cmd = [str(nx_extract), str(keys.resolve()), "--aoc", str(pkg), str(out_img)]
        if tid:
            cmd.append(f"{tid:016x}")
        cmd.append("--romfs-image")
        rep.log(f"Extracting DLC #{dlc_index} ({tid:016x}) from {pkg.name} -> {out_img.name}")
        got = run_extract(cmd, env, rep, allow_damaged)
        if damaged is not None:
            damaged += [f"DLC {dlc_index}: {f}" for f in got]
        extracted.append(out_img)
    return extracted


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-dir", type=Path, help="Destination work directory (holds extract/, pc/, pc-spv-light/, profile/)")
    parser.add_argument("--base", type=Path, default=None, help="Path to base Splatoon 3 NSP/XCI")
    parser.add_argument("--update", type=Path, default=None, help="Path to Splatoon 3 update NSP")
    parser.add_argument("--dlc", type=Path, action="append", default=[], help="Optional Splatoon 3 DLC NSP/NSZ/XCI (repeatable)")
    parser.add_argument("--keys", type=Path, default=None, help="Path to prod.keys")
    parser.add_argument("--decrypted", type=Path, default=None, help="Optional pre-extracted directory containing ExeFS and RomFS.img (or RomFS/)")
    parser.add_argument("--grid0-mods", type=Path, default=None, help="Optional GRID0+ mods directory containing IPS patches")
    parser.add_argument("--mods-dir", type=Path, default=None, help="Optional mods directory containing ExeFS modules and IPS/pchtxt patches")
    parser.add_argument("--mods-off", default="", help="Slash-separated disabled mod names")
    parser.add_argument("--toolchain-dir", type=Path, default=None, help="Portable clang/cmake/ninja/python toolchain root")
    parser.add_argument("--nx-extract", type=Path, default=None, help="Path to nx_extract executable")
    parser.add_argument("--dmsh-xlate", type=Path, default=None, help="Path to dmsh_xlate executable")
    parser.add_argument("--jobs", "-j", type=int, default=max(1, os.cpu_count() or 4), help="Parallel build/shader workers")
    parser.add_argument("--recompile-only", action="store_true", help="Recompile from existing extract/ inside --work-dir")
    parser.add_argument("--relink-only", action="store_true", help="Only refresh pc/linked/ overrides and rebuild inkypaint-aot-run.exe")
    parser.add_argument("--skip-shaders", action="store_true", help="Skip shader split and SPIR-V translation if already present")
    parser.add_argument("--skip-prewarm", action="store_true", help="Skip Vulkan pipeline prewarm boot")
    parser.add_argument("--allow-damaged", action="store_true",
                        help="Extract files that fail the NCA's hash check as they are (nx_extract --allow-damaged) instead of stopping; they are listed in extract/" + DAMAGED_RECORD)
    parser.add_argument("--progress", choices=("text", "json"), default="text")
    parser.add_argument("--check-toolchain", action="store_true", help="Validate bundled toolchain and exit")
    args = parser.parse_args()

    rep = Reporter(args.progress == "json")
    if args.check_toolchain:
        return check_toolchain(args, rep)

    if not args.work_dir:
        parser.error("--work-dir is required unless --check-toolchain is set")

    try:
        work_dir = args.work_dir.resolve()
        work_dir.mkdir(parents=True, exist_ok=True)
        extract_dir = work_dir / "extract"
        exefs_dir = extract_dir / "ExeFS"
        romfs_img = extract_dir / "RomFS.img"
        aoc_dir = work_dir / "aoc"
        pc_dir = work_dir / "pc"
        shader_pkg = work_dir / "shader-pkg"
        shader_map = work_dir / "shader-map.tsv"
        shader_facts = work_dir / "shader-facts.tsv"
        spv_dir = work_dir / "pc-spv-light"
        pipeline_cache = pc_dir / "vk-pipeline-win.cache"
        runner_exe = pc_dir / "build" / "aot" / ("inkypaint-aot-run.exe" if sys.platform == "win32" else "inkypaint-aot-run")

        tc_bin = find_toolchain_bin(args.toolchain_dir)
        if not tc_bin:
            if sys.platform == "win32":
                raise RuntimeError("Portable compiler toolchain (clang++, cmake, ninja) not found")
            missing_tools = [t for t in ("clang++", "cmake", "ninja") if not shutil.which(t)]
            raise RuntimeError(
                "Compiler toolchain not found (missing on PATH: " +
                (", ".join(missing_tools) if missing_tools else "clang++/cmake") +
                "). Install clang, cmake, and ninja with your package manager."
            )
        env = build_env(tc_bin)
        py = sys.executable

        nx_extract = find_tool(args.nx_extract, "nx_extract", [
            REPO_ROOT / "dm/tools/nx_extract_bin/nx_extract.exe",
            REPO_ROOT.parent / "nxnative-scratch/nx-extract/nx_extract.exe",
        ])
        dmsh_xlate = find_tool(args.dmsh_xlate, "dmsh_xlate", [
            REPO_ROOT / "dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate.exe",
            REPO_ROOT.parent / "nxnative-scratch/dmsh-xlate/dmsh_xlate.exe",
        ])

        total_stages = 2 if args.relink_only else (4 if args.skip_prewarm else 5)

        # Stage 1: Extract or verify game files
        damaged: list[str] = []
        extracted_now = False
        if not args.relink_only:
            rep.stage(1, total_stages, "Game files", "Checking extracted game files", 0.05)
            if args.decrypted:
                src_dec = args.decrypted.resolve()
                if not (src_dec / "ExeFS").is_dir():
                    raise RuntimeError(f"Missing ExeFS directory in {src_dec}")
                if src_dec != extract_dir:
                    extract_dir.mkdir(parents=True, exist_ok=True)
                    if exefs_dir.exists():
                        shutil.rmtree(exefs_dir)
                    shutil.copytree(src_dec / "ExeFS", exefs_dir)
                    src_romfs = src_dec / "RomFS.img"
                    if src_romfs.is_file() and src_romfs != romfs_img:
                        shutil.copy2(src_romfs, romfs_img)
                    src_aoc = src_dec / "aoc"
                    if src_aoc.is_dir() and src_aoc.resolve() != aoc_dir.resolve():
                        aoc_dir.mkdir(parents=True, exist_ok=True)
                        for item in src_aoc.iterdir():
                            dst_item = aoc_dir / item.name
                            if item.is_file():
                                shutil.copy2(item, dst_item)
                            elif item.is_dir():
                                if dst_item.exists():
                                    shutil.rmtree(dst_item)
                                shutil.copytree(item, dst_item)
            elif not args.recompile_only:
                if not args.base or not args.keys:
                    if not (exefs_dir.is_dir() and romfs_img.is_file()):
                        raise RuntimeError("Provide --base and --keys (or --decrypted / --recompile-only)")
                else:
                    if not nx_extract:
                        raise RuntimeError("nx_extract executable not found")
                    extract_dir.mkdir(parents=True, exist_ok=True)
                    if exefs_dir.exists():
                        shutil.rmtree(exefs_dir)
                    upd_arg = str(args.update.resolve()) if args.update else "-"
                    rep.stage(1, total_stages, "Extracting game files", "Decrypting NSPs into RomFS.img and ExeFS", 0.10)
                    damaged += run_extract([
                        str(nx_extract),
                        str(args.keys.resolve()),
                        str(args.base.resolve()),
                        upd_arg,
                        str(extract_dir),
                        "--romfs-image",
                    ], env, rep, args.allow_damaged)
                    extracted_now = True
            if args.dlc:
                if not args.keys or not args.keys.is_file():
                    raise RuntimeError("Provide --keys to extract --dlc package(s)")
                if not nx_extract:
                    raise RuntimeError("nx_extract executable not found")
                rep.stage(1, total_stages, "Extracting DLC", "Decrypting DLC add-on content RomFS image(s)", 0.22)
                extract_dlc_packages(nx_extract, args.keys, args.dlc, aoc_dir, env, rep, args.allow_damaged, damaged)
                extracted_now = True
            if extracted_now:
                write_damaged_record(extract_dir, damaged, rep)
            if not (exefs_dir / "main").is_file():
                raise RuntimeError(f"Missing extracted ExeFS/main in {exefs_dir}")
            if not romfs_img.is_file():
                raise RuntimeError(f"Missing extracted RomFS.img in {extract_dir}")

        profile_file = ensure_profile(work_dir, rep)

        # Stage 2: Recompile / Relink PC AOT + Vulkan executable
        aot_stage = 1 if args.relink_only else 2
        rep.stage(aot_stage, total_stages, "Recompiling game",
                  "Linking overrides and building x86-64 AOT + Vulkan executable", 0.35)
        build_cmd = [
            py, str(REPO_ROOT / "dm/pc/aot/tools/build_pc_title.py"),
            str(exefs_dir), str(pc_dir),
            "--window",
            "--jobs", str(args.jobs),
        ]
        if tc_bin and tc_bin.parent not in (Path("/usr"), Path("/usr/local"), Path("/")):
            build_cmd += ["--toolchain-dir", str(tc_bin.parent)]
        if args.relink_only:
            build_cmd.append("--skip-lift")
        elif args.recompile_only:
            images_dir = pc_dir / "images"
            gen_dir = pc_dir / "generated"
            # If lift-inputs.stamp already exists, let build_pc_title.py compare tool/patch hashes
            # (lift.py uses write_if_changed, so lifter fixes only recompile affected chunks).
            # Only pass --skip-lift when upgrading an older work dir that predates lift-inputs.stamp.
            if not (images_dir / "lift-inputs.stamp").is_file():
                want_mods_list = ["rtld", "main", "sdk"]
                if args.mods_dir and args.mods_dir.is_dir():
                    tools_dir = REPO_ROOT / "dm" / "tools"
                    if str(tools_dir) not in sys.path:
                        sys.path.insert(0, str(tools_dir))
                    import grid0_ips
                    for mod in grid0_ips.collect_enabled_mods(args.mods_dir.resolve(), args.mods_off):
                        ex = mod / "exefs"
                        if not ex.is_symlink() and ex.is_dir():
                            for idx in range(10):
                                sub = f"subsdk{idx}"
                                if (ex / sub).is_file() and sub not in want_mods_list:
                                    want_mods_list.append(sub)
                have_lifted = all(
                    (images_dir / f"{m}.img").is_file()
                    and (images_dir / f"{m}.json").is_file()
                    and (gen_dir / f"{m}_table.cpp").is_file()
                    for m in want_mods_list
                )
                patches_match = True
                if args.mods_dir and args.mods_dir.is_dir():
                    tools_dir = REPO_ROOT / "dm" / "tools"
                    if str(tools_dir) not in sys.path:
                        sys.path.insert(0, str(tools_dir))
                    import grid0_ips
                    want_stamp = grid0_ips.mods_exefs_stamp(args.mods_dir.resolve(), args.mods_off)
                    ms_path = pc_dir / "linked" / "mods.stamp"
                    if not ms_path.is_file():
                        ms_path = images_dir / "mods.stamp"
                    have_stamp = ms_path.read_text(encoding="utf-8", errors="replace").strip() if ms_path.is_file() else ""
                    patches_match = (have_stamp == want_stamp)
                elif args.grid0_mods and args.grid0_mods.is_dir():
                    main_bid = read_nso_build_id(exefs_dir / "main")
                    ips_pattern = f"{main_bid}.ips" if main_bid else "*.ips"
                    want_mods = sorted({
                        p.parent.parent.name
                        for p in args.grid0_mods.resolve().rglob(ips_pattern)
                        if p.is_file() and len(p.parents) >= 2
                    })
                    stamp_path = pc_dir / "linked" / "grid0-patches.stamp"
                    if not stamp_path.is_file():
                        stamp_path = images_dir / "grid0-patches.stamp"
                    have_mods = (
                        [ln.strip() for ln in stamp_path.read_text(encoding="utf-8", errors="replace").splitlines() if ln.strip()]
                        if stamp_path.is_file()
                        else []
                    )
                    patches_match = bool(want_mods) and sorted(have_mods) == want_mods
                if have_lifted and patches_match:
                    build_cmd.append("--skip-lift")
        if args.mods_dir and args.mods_dir.is_dir():
            build_cmd += ["--mods-dir", str(args.mods_dir.resolve())]
            if args.mods_off:
                build_cmd += ["--mods-off", args.mods_off]
        elif args.grid0_mods and args.grid0_mods.is_dir():
            build_cmd += ["--grid0-mods", str(args.grid0_mods.resolve())]
        run_step(build_cmd, env, rep)
        copy_runtime_dlls(tc_bin, runner_exe.parent, rep)

        if args.relink_only:
            rep.stage(2, total_stages, "Finished", "Relink and runtime rebuild complete", 1.0)
            rep.emit("done", runner=str(runner_exe), work_dir=str(work_dir))
            return 0

        aoc_sources = discover_aoc_sources(aoc_dir)
        want_aoc_stamp = aoc_shader_stamp(aoc_sources)
        aoc_stamp_file = shader_pkg / ".aoc-shaders.stamp"
        have_aoc_stamp = aoc_stamp_file.read_text(encoding="utf-8").strip() if aoc_stamp_file.is_file() else ""
        aoc_shaders_changed = bool(want_aoc_stamp) and (have_aoc_stamp != want_aoc_stamp)
        skip_existing_shaders = (args.skip_shaders or args.recompile_only) and not aoc_shaders_changed

        # Stage 3: Split NVN shaders from RomFS + ExeFS/main (+ optional DLC AOC RomFS images)
        rep.stage(3, total_stages, "Extracting shaders",
                  "Scanning RomFS, DLC, and main for NVN shaders" if aoc_sources else "Scanning RomFS and main for NVN shaders",
                  0.60)
        has_pkg = shader_pkg.is_dir() and any(shader_pkg.glob("*.bin"))
        if not (skip_existing_shaders and has_pkg and shader_facts.is_file()):
            shader_pkg.mkdir(parents=True, exist_ok=True)
            split_env = env.copy()
            split_env["DM_GAME"] = TITLE_ID
            split_env["DM_GAMES_DIR"] = str(work_dir / "profile")
            split_env["J"] = str(args.jobs)
            split_cmd = [
                py, str(REPO_ROOT / "dm/gfx/tools/shader_split.py"),
                str(romfs_img),
                str(exefs_dir / "main"),
                str(shader_pkg),
                str(shader_map),
                str(shader_facts),
            ]
            if aoc_sources:
                split_cmd += ["", "", ",".join(str(p) for p in aoc_sources)]
            run_step(split_cmd, split_env, rep)
            aoc_stamp_file.write_text(want_aoc_stamp + "\n", encoding="utf-8")

        # Stage 4: Translate NVN shaders to Vulkan SPIR-V
        rep.stage(4, total_stages, "Translating shaders", "Exporting Vulkan SPIR-V shader pack", 0.78)
        has_spv = spv_dir.is_dir() and any(spv_dir.glob("*.spv"))
        spv_stamp_ok = False
        try:
            spv_stamp_ok = (spv_dir / ".spv-version").read_text(encoding="utf-8").strip() == "2"
        except OSError:
            spv_stamp_ok = False
        if not (skip_existing_shaders and has_spv and spv_stamp_ok):
            if not dmsh_xlate:
                raise RuntimeError("dmsh_xlate executable not found")
            export_cmd = [
                py, str(REPO_ROOT / "scripts/export_pc_shader_pack.py"),
                str(shader_pkg), str(spv_dir),
                "--translator", str(dmsh_xlate),
                "--jobs", str(args.jobs),
            ]
            if shader_facts.is_file():
                export_cmd += ["--facts", str(shader_facts)]
            run_step(export_cmd, env, rep)

        # Stage 5: Optional Vulkan pipeline prewarm (keep existing cache on recompiles)
        has_cache = pipeline_cache.is_file() and pipeline_cache.stat().st_size > 0
        if not args.skip_prewarm and not (skip_existing_shaders and has_cache):
            rep.stage(5, total_stages, "Prewarming pipelines", "Building local Vulkan pipeline cache", 0.90)
            if not dmsh_xlate:
                raise RuntimeError("dmsh_xlate executable not found")
            prewarm_cmd = [
                py, str(REPO_ROOT / "scripts/export_pc_shader_pack.py"),
                str(shader_pkg), str(spv_dir),
                "--translator", str(dmsh_xlate),
                "--jobs", str(args.jobs),
                "--prewarm-runner", str(runner_exe),
                "--prewarm-linked", str(pc_dir / "linked"),
                "--prewarm-romfs", str(romfs_img),
                "--prewarm-profile", str(profile_file),
                "--pipeline-cache", str(pipeline_cache),
            ]
            if shader_facts.is_file():
                prewarm_cmd += ["--facts", str(shader_facts)]
            try:
                run_step(prewarm_cmd, env, rep)
            except Exception as prewarm_err:
                # Prewarm is an optional cache warmup; never block launching an otherwise ready build.
                if pipeline_cache.is_file() and pipeline_cache.stat().st_size == 0:
                    pipeline_cache.unlink(missing_ok=True)
                rep.log(f"Warning: optional pipeline prewarm skipped ({prewarm_err}). Pipelines will compile on first play.")

        rep.progress(1.0, "Ready to play")
        rep.emit("done", runner=str(runner_exe), work_dir=str(work_dir))
        return 0
    except PackageDamaged as err:
        # For the launcher: the files, so it can ask whether to continue with --allow-damaged
        rep.emit("damaged", count=err.count, files=err.files[:DAMAGED_LIST_CAP], listed=min(len(err.files), DAMAGED_LIST_CAP))
        if not rep.json_mode:
            print(f"ERROR: {err}", file=sys.stderr, flush=True)
            print(f"Files: " + ", ".join(err.files[:10]) + (" ..." if len(err.files) > 10 else ""), file=sys.stderr, flush=True)
        else:
            rep.emit("error", msg=str(err))
        return 3
    except Exception as err:
        rep.emit("error", msg=str(err))
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
