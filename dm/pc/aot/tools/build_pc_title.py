#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""End-to-end PC AOT + Vulkan build driver for a decrypted Switch ExeFS directory.

Automates:
  1. NSO extraction (nso.py)
  2. Static cross-module prelinking (link_images.py)
  3. Function discovery (funcs.py)
  4. AArch64 -> C++20 lifting (lift.py)
  5. CMake Release build of inkypaint-aot-run linked with the Vulkan NVN engine
     and RT_FORCE_INLINE enabled for 60 fps locked execution.
"""

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys


TOOLS_DIR = Path(__file__).resolve().parent
PC_DIR = TOOLS_DIR.parents[1]


def run(cmd: list[str], cwd: Path | None = None):
    print("+", " ".join(cmd), flush=True)
    res = subprocess.run(cmd, cwd=cwd)
    if res.returncode != 0:
        sys.exit(res.returncode)


def _hash_file_meta(h: "hashlib._Hash", label: str, path: Path):
    st = path.stat()
    h.update(f"{label}|{st.st_size}|{st.st_mtime_ns}\n".encode("utf-8"))


def compute_lift_fingerprint(
    exefs: Path,
    grid0_mods: Path | None,
    modules: list[str],
    chunk: int,
    only_file: Path | None,
) -> str:
    h = hashlib.sha256()
    h.update(f"modules={','.join(modules)}|chunk={chunk}\n".encode("utf-8"))
    if exefs.is_dir():
        for p in sorted(exefs.iterdir(), key=lambda x: x.name.lower()):
            if p.is_file():
                _hash_file_meta(h, f"exefs/{p.name}", p)
    if grid0_mods is not None and grid0_mods.is_dir():
        ips_files = sorted(
            (p for p in grid0_mods.rglob("*") if p.is_file() and p.suffix.lower() == ".ips"),
            key=lambda x: x.relative_to(grid0_mods).as_posix().lower(),
        )
        for p in ips_files:
            _hash_file_meta(h, f"ips/{p.relative_to(grid0_mods).as_posix()}", p)
    else:
        h.update(b"ips=none\n")
    if only_file is not None and only_file.is_file():
        _hash_file_meta(h, "only_file", only_file)
    for p in sorted(TOOLS_DIR.glob("*.py"), key=lambda x: x.name.lower()):
        if p.name in {"build_pc_title.py", "link_images.py"}:
            continue
        _hash_file_meta(h, f"tool/{p.name}", p)
    return h.hexdigest()


def compute_link_fingerprint(images: Path) -> str:
    h = hashlib.sha256()
    if images.is_dir():
        for p in sorted(images.iterdir(), key=lambda x: x.name.lower()):
            if p.is_file() and (p.suffix in {".img", ".json"} or p.name == "grid0-patches.stamp"):
                _hash_file_meta(h, f"img/{p.name}", p)
    for name in ("link_images.py", "bootstrap_overrides.py"):
        p = TOOLS_DIR / name
        if p.is_file():
            _hash_file_meta(h, f"tool/{name}", p)
    return h.hexdigest()


def compute_runtime_fingerprint() -> str:
    # ZIP extraction and AppImage mounts can give changed sources older mtimes
    # than the previous build's objects. Key the host compile commands on bytes.
    dm = PC_DIR.parent
    roots = (PC_DIR, dm / "gfx" / "nvn", dm / "gfx" / "tex", dm / "host")
    extensions = {".c", ".cc", ".cpp", ".mm", ".h", ".hpp", ".inc", ".inl", ".cmake"}
    h = hashlib.sha256()
    for root in roots:
        for source in sorted(root.rglob("*")):
            if (source.suffix in extensions or source.name == "CMakeLists.txt") and source.is_file():
                if root == dm / "host" and source.suffix not in {".h", ".inc"}:
                    continue
                h.update(source.relative_to(dm).as_posix().encode("utf-8") + b"\0")
                h.update(hashlib.sha256(source.read_bytes()).digest())
    return h.hexdigest()


def lifted_outputs_ready(images: Path, gen: Path, modules: list[str]) -> bool:
    for mod in modules:
        if not (images / f"{mod}.img").is_file():
            return False
        if not (images / f"{mod}.json").is_file():
            return False
        if not (gen / f"{mod}_table.cpp").is_file():
            return False
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exefs", type=Path, help="path to unpacked Switch ExeFS directory (rtld, main, subsdk*, sdk)")
    parser.add_argument("work_dir", type=Path, help="scratch work directory outside this repository")
    parser.add_argument("--modules", default="rtld,main,sdk",
                        help="comma-separated module names to lift and compile (default: rtld,main,sdk)")
    parser.add_argument("--chunk", type=int, default=1000, help="functions per generated C++ file (default: 1000)")
    parser.add_argument("--only-file", type=Path, default=None, help="optional address subset file for bring-up")
    parser.add_argument("--window", action="store_true", help="enable GLFW desktop window presentation")
    parser.add_argument("--arch", default="", help="optional macOS CMAKE_OSX_ARCHITECTURES (e.g. x86_64)")
    parser.add_argument("--jobs", "-j", type=int, default=os.cpu_count() or 4, help="parallel CMake build jobs")
    parser.add_argument("--no-force-inline", action="store_true", help="disable RT_FORCE_INLINE (faster compile, slower runtime)")
    parser.add_argument("--o0-files", default="", help="comma-separated lifted .cpp basenames to compile at -O0")
    parser.add_argument("--skip-lift", action="store_true", help="reuse existing images/ and generated/ sources")
    parser.add_argument("--force-lift", action="store_true", help="force re-extracting and re-lifting even if inputs are unchanged")
    parser.add_argument("--skip-build", action="store_true", help="only extract, link, and lift without running CMake")
    parser.add_argument("--grid0-mods", type=Path, default=None, help="optional Grid0+ mods directory containing IPS patches")
    args = parser.parse_args()

    py = sys.executable
    work = args.work_dir.resolve()
    images = work / "images"
    linked = work / "linked"
    gen = work / "generated"
    build = work / "build"
    for d in (images, gen):
        d.mkdir(parents=True, exist_ok=True)

    modules = [m.strip() for m in args.modules.split(",") if m.strip()]
    if not modules:
        parser.exit(2, "Specify at least one module in --modules\n")

    exefs_dir = args.exefs.resolve()
    grid0_mods_dir = args.grid0_mods.resolve() if args.grid0_mods is not None else None
    only_file_path = args.only_file.resolve() if args.only_file is not None else None

    lift_stamp = images / "lift-inputs.stamp"
    want_lift_fp = compute_lift_fingerprint(exefs_dir, grid0_mods_dir, modules, args.chunk, only_file_path)
    have_lift_fp = lift_stamp.read_text(encoding="utf-8", errors="replace").strip() if lift_stamp.is_file() else ""
    can_reuse_lift = (
        not args.force_lift
        and lifted_outputs_ready(images, gen, modules)
        and (args.skip_lift or have_lift_fp == want_lift_fp)
    )

    did_lift = False
    if can_reuse_lift:
        print("Reusing up-to-date lifted AOT sources (runtime/incremental rebuild)", flush=True)
        if not lift_stamp.is_file():
            lift_stamp.write_text(want_lift_fp + "\n", encoding="utf-8")
    else:
        did_lift = True
        nso_cmd = [py, str(TOOLS_DIR / "nso.py"), str(exefs_dir), str(images), "--no-elf"]
        if grid0_mods_dir is not None:
            nso_cmd += ["--grid0-mods", str(grid0_mods_dir)]
        run(nso_cmd)

    link_stamp = linked / "link-inputs.stamp"
    want_link_fp = compute_link_fingerprint(images)
    have_link_fp = link_stamp.read_text(encoding="utf-8", errors="replace").strip() if link_stamp.is_file() else ""
    if not did_lift and (linked / "startup.tsv").is_file() and have_link_fp == want_link_fp:
        print("Reusing up-to-date prelinked images", flush=True)
    else:
        if linked.exists():
            shutil.rmtree(linked)
        run([py, str(TOOLS_DIR / "link_images.py"), str(images), str(linked)])
        stamp = images / "grid0-patches.stamp"
        if stamp.exists():
            shutil.copy2(stamp, linked / "grid0-patches.stamp")
        link_stamp.write_text(want_link_fp + "\n", encoding="utf-8")

    if did_lift:
        for mod in modules:
            run([py, str(TOOLS_DIR / "funcs.py"), str(images), mod])
            lift_cmd = [
                py, str(TOOLS_DIR / "lift.py"), str(images), mod, str(gen),
                "--chunk", str(args.chunk), "--include-leaf-returns",
                "--jobs", str(max(1, args.jobs)),
            ]
            if only_file_path:
                lift_cmd += ["--only-file", str(only_file_path)]
            run(lift_cmd)
        lift_stamp.write_text(want_lift_fp + "\n", encoding="utf-8")

    if args.skip_build:
        print(f"Generated PC AOT sources in {gen} and linked images in {linked}")
        return

    want_force_inline = "OFF" if args.no_force_inline else "ON"
    want_window = "ON" if args.window else "OFF"
    want_modules_str = ";".join(modules)
    want_o0_str = ";".join(f.strip() for f in args.o0_files.split(",") if f.strip()) if args.o0_files else ""
    runtime_fingerprint = compute_runtime_fingerprint()

    cmake_cmd = [
        "cmake", "-S", str(PC_DIR), "-B", str(build),
        "-DCMAKE_BUILD_TYPE=Release",
        "-DINKYPAINT_PC_AOT=ON",
        f"-DINKYPAINT_AOT_FORCE_INLINE={want_force_inline}",
        f"-DINKYPAINT_PC_WINDOW={want_window}",
        f"-DINKYPAINT_AOT_RUN_MODULE={want_modules_str}",
        f"-DINKYPAINT_AOT_RUN_SOURCES={gen}",
        f"-DINKYPAINT_PC_RUNTIME_FINGERPRINT:STRING={runtime_fingerprint}",
    ]
    use_ninja = bool(shutil.which("ninja"))
    if use_ninja:
        cmake_cmd += ["-G", "Ninja"]
    clang_cxx = None
    if sys.platform.startswith("linux") or sys.platform == "win32":
        clang_c = shutil.which("clang")
        clang_cxx = shutil.which("clang++")
        if clang_c and clang_cxx:
            cmake_cmd += [f"-DCMAKE_C_COMPILER={clang_c}", f"-DCMAKE_CXX_COMPILER={clang_cxx}"]
        if sys.platform.startswith("linux") and shutil.which("ld.lld"):
            try:
                probe = subprocess.run(["ld.lld", "--version"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                if probe.returncode == 0:
                    cmake_cmd += ["-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld"]
            except OSError:
                pass

    # If an existing CMakeCache points at a different source tree or compiler (e.g., dev checkout vs bundled launcher),
    # clear the stale cache so CMake can reconfigure cleanly instead of aborting.
    cache_file = build / "CMakeCache.txt"
    need_configure = True
    if cache_file.is_file():
        cache_text = cache_file.read_text(encoding="utf-8", errors="replace")
        want_src = PC_DIR.resolve().as_posix().lower()
        want_cxx = Path(clang_cxx).resolve().as_posix().lower() if clang_cxx else ""
        want_gen = gen.resolve().as_posix().lower()
        stale = False
        opts_match = True
        cache_vals: dict[str, str] = {}
        for line in cache_text.splitlines():
            if "=" not in line or line.startswith(("//", "#")):
                continue
            k, v = line.split("=", 1)
            cache_vals[k] = v
            if k == "CMAKE_HOME_DIRECTORY:INTERNAL":
                if Path(v).resolve().as_posix().lower() != want_src:
                    stale = True
            elif want_cxx and k == "CMAKE_CXX_COMPILER:FILEPATH":
                if Path(v).resolve().as_posix().lower() != want_cxx:
                    stale = True
        if stale:
            print(f"Clearing stale CMake cache in {build}", flush=True)
            for fname in ("CMakeCache.txt", "build.ninja", "rules.ninja", ".ninja_deps", ".ninja_log"):
                (build / fname).unlink(missing_ok=True)
            cmake_files = build / "CMakeFiles"
            if cmake_files.is_dir():
                shutil.rmtree(cmake_files)
        else:
            have_gen = Path(cache_vals.get("INKYPAINT_AOT_RUN_SOURCES:PATH", "")).resolve().as_posix().lower() if cache_vals.get("INKYPAINT_AOT_RUN_SOURCES:PATH") else ""
            if (
                cache_vals.get("INKYPAINT_AOT_FORCE_INLINE:BOOL") != want_force_inline
                or cache_vals.get("INKYPAINT_PC_WINDOW:BOOL") != want_window
                or cache_vals.get("INKYPAINT_AOT_RUN_MODULE:STRING") != want_modules_str
                or have_gen != want_gen
                or cache_vals.get("INKYPAINT_AOT_O0_FILES:STRING", "") != want_o0_str
                or cache_vals.get("INKYPAINT_PC_RUNTIME_FINGERPRINT:STRING") != runtime_fingerprint
            ):
                opts_match = False
            build_ninja = build / "build.ninja"
            cmake_lists_fresh = (
                build_ninja.is_file()
                and build_ninja.stat().st_mtime_ns >= (PC_DIR / "CMakeLists.txt").stat().st_mtime_ns
                and build_ninja.stat().st_mtime_ns >= (PC_DIR / "aot" / "CMakeLists.txt").stat().st_mtime_ns
            )
            if not did_lift and opts_match and use_ninja and cmake_lists_fresh:
                need_configure = False
    if want_o0_str:
        cmake_cmd.append(f"-DINKYPAINT_AOT_O0_FILES={want_o0_str}")
    if args.arch:
        cmake_cmd.append(f"-DCMAKE_OSX_ARCHITECTURES={args.arch}")
    if need_configure:
        run(cmake_cmd)
    else:
        print("Reusing existing CMake/Ninja configuration (incremental build)", flush=True)
    run(["cmake", "--build", str(build), "--config", "Release", "--target", "inkypaint-aot-run",
         "--parallel", str(max(1, args.jobs))])

    print(f"\nBuilt inkypaint-aot-run in {build}")
    print("Run with:")
    print(f"  DM_ROMFS=/path/to/RomFS.img DM_PC_SHADER_DIR=/path/to/spv "
          f"DM_PC_PIPELINE_CACHE={work}/vk-pipeline.cache DM_PC_WINDOW={'1' if args.window else '0'} DM_PC_FPS=60 \\")
    print(f"    {build}/aot/inkypaint-aot-run {linked} --boot /path/to/game.tsv")


if __name__ == "__main__":
    main()
